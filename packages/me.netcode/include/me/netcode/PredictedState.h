#pragma once
// Prediction of the own entity beyond movement (docs/design/realtime-interactions.md, stage 2): components marked
// predicted (ComponentDesc::predicted, C# [Predicted]) of an entity a player owns are computed by game code in fixed
// steps on both sides from the same inputs. Step k covers network time [k*h, (k+1)*h) (h = 1 / kPredictionStepRate).
//
//   client: runs step k as soon as its time has come (immediate response), keeps a copy of the predicted state after
//           every step; the server's confirmation of step k carries the state it computed: equal -> confirmed, else
//           the client goes back to the server's state and runs the steps after k again (replay), the visible jump is
//           blended out.
//   server: runs step k once the player's inputs up to (k+1)*h are all here (the watermark), or once waiting longer
//           would be more than the input age limit; never ahead of its own time.
//
// The Transform takes part too (game code may move the entity: root motion of actions), unless the entity has a
// CharacterController (moved by the movement prediction of ClientHost). The owner gets predicted components only
// through the confirmation, never through snapshots (it changes them itself).
#include <cstdint>
#include <span>
#include <vector>

#include "me/net/BitStream.h"
#include "me/netcode/NetTime.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me {

inline constexpr uint32_t kPredictionStepRate = 60;
inline constexpr NetTime kPredictionStep = kNetSecond / kPredictionStepRate;  // 16666 us
inline int64_t predictionStepAt(NetTime t) { return t >= 0 ? t / kPredictionStep : -1; }
inline NetTime predictionStepStart(int64_t step) { return step * kPredictionStep; }

// One step of predicted game code for one entity.
struct PredictionStep {
    EntityId entity = kInvalidEntity;
    ClientId owner = kNoClient;
    int64_t index = 0;
    NetTime start = 0;      // [start, end): the inputs of this step
    NetTime end = 0;
    bool replay = false;    // client: run again after a correction (its effects already happened once)
    bool provisional = false;  // client: the step in progress, with the inputs so far (run again next frame)
};

// Who a predicted event is: the entity, the step that emitted it, its type and its number among the events of that
// type in the step. The client sends each one once; one a final run no longer emits is rejected (its effects go
// back), one of a step the server confirmed is final.
struct PredictionKey {
    EntityId entity = kInvalidEntity;
    uint32_t type = 0;
    int64_t step = 0;
    uint32_t ordinal = 0;
    bool operator==(const PredictionKey&) const = default;
};

// Which components are predicted, and copies of them: [u64 presence mask][the components present, in order].
class PredictedComponents {
public:
    void init(const ComponentRegistry& registry);
    bool any() const { return !predicted_.empty(); }
    const std::vector<ComponentId>& predicted() const { return predicted_; }
    // The components of `e` that take part (Transform unless it has a CharacterController, + the predicted ones),
    // as a presence mask over list(): bit i = list()[i].
    const std::vector<ComponentId>& list() const { return list_; }
    // True when `e` is predicted for its owner: it has at least one predicted component.
    bool isPredicted(const World& world, EntityId e) const;
    bool takesPart(const World& world, EntityId e, ComponentId c) const;

    void capture(const World& world, EntityId e, std::vector<uint8_t>& out) const;
    void restore(World& world, EntityId e, std::span<const uint8_t> state) const;
    // Equal within a small tolerance for floats (both sides compute the same, the network quantizes nothing here,
    // but a component may hold values game code rounds differently): tolerance in the field's units.
    bool equal(std::span<const uint8_t> a, std::span<const uint8_t> b, float tolerance = 1e-4f) const;
    // The Transform position of a copy (false: no Transform in it).
    bool position(std::span<const uint8_t> state, WorldPosition& out) const;
    // Network: every field of every component present (full values; the owner has no baseline for them).
    void write(BitWriter& w, std::span<const uint8_t> state) const;
    bool read(BitReader& r, std::vector<uint8_t>& out) const;

private:
    const ComponentRegistry* registry_ = nullptr;
    std::vector<ComponentId> predicted_;  // flagged predicted
    std::vector<ComponentId> list_;       // Transform first, then the predicted ones
    ComponentId transform_ = kInvalidComponent;
    ComponentId character_ = kInvalidComponent;
};

}  // namespace me

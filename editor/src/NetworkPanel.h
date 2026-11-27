#pragma once
// The Network window: what play mode's server sends (kB/s over the last two minutes, one sample per second) and
// what every test client received, applied and predicted.
#include <cstdint>

#include "PanelContext.h"
#include "me/replication/MapInstance.h"

namespace me::editor {

class NetworkPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    void reset();           // play mode starts: the graphs begin empty
    void sample(float dt);  // every frame of play mode: one sample of the viewed instance's counters per second

private:
    static constexpr int kHistory = 120;
    float timer_ = 0;
    uint64_t lastReliable_ = 0, lastUnreliable_ = 0;
    float reliableKBs_[kHistory] = {};
    float unreliableKBs_[kHistory] = {};
    int offset_ = 0;
    MapInstanceId instance_ = 0;  // the instance the numbers come from (another one: its own counters)
};

}  // namespace me::editor

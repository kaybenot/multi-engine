#pragma once
// Window > Analysis > Events: the local events of each play world, live: who emitted them, which handlers they reached,
// with "pause on emit" per type and a form to send one by hand.
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "PanelContext.h"

namespace me::editor {

class EventsPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    void update();  // every frame of play mode: tracing in the play worlds while the window records; "pause on emit"
    void reset() {  // play mode ends: its records are gone
        seen_.clear();
        selectedRecord_ = 0;
    }

private:
    int world_ = -1;  // play world index; -1 = the one in the scene view
    bool recording_ = true;
    bool autoScroll_ = true;
    bool scrollToSelection_ = false;
    int capacity_ = 5000;
    char filter_[96] = {};
    uint32_t selectedType_ = 0;    // type hash (same in every world); 0 = all
    uint64_t selectedRecord_ = 0;  // trace record id
    std::unordered_set<uint32_t> hidden_;   // type hashes left out of the log
    std::unordered_set<uint32_t> breakOn_;  // type hashes that pause play mode when emitted
    std::unordered_map<uint32_t, std::vector<uint8_t>> draft_;  // "Send" values per type
    std::vector<uint64_t> seen_;  // per play world: newest trace id checked for "pause on emit"
};

}  // namespace me::editor

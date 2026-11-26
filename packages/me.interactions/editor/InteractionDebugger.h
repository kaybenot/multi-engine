#pragma once
// The Interaction Debugger window (package me.interactions): see InteractionDebugger.cpp.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "me/core/Types.h"
#include "me/netcode/NetTime.h"

namespace me::editor {

class EditorContext;

class InteractionDebugger {
public:
    explicit InteractionDebugger(EditorContext& context);
    void drawWindow(bool& open);
    void record();   // every frame: captures while recording in play mode (also with the window closed)
    void capture();
    bool save();
    bool open(const std::filesystem::path& file);

private:
    struct Resolution {
        uint64_t id = 0;
        uint32_t type = 0;
        uint8_t policy = 0;
        uint32_t source = 0, target = 0, judge = 0, group = 0;
        NetTime contact = 0, judgeTime = 0, resolvedAt = 0;
        bool inputsComplete = true, sourceInterrupted = false, afterView = false;
        uint32_t outcome = 0, reason = 0;
        NetTime phase = -1;      // the judge's own action's phase when it saw the contact
        std::string windows;     // its open windows then ("block 0-150 ms")
    };
    struct InputMark {
        ClientId client;
        NetTime time;
        uint16_t channel;
    };
    struct PlayerFrame {
        ClientId client = 0;
        uint8_t tier = 0;
        NetTime delay = 0;
        float lagMs = 0.0f;
        NetTime watermark = kNoNetTime;
    };
    struct Prediction {
        ClientId client;
        uint64_t judged, predicted, matched, corrected, late;
    };
    struct Frame {
        NetTime now = 0;
        std::vector<PlayerFrame> players;
        std::vector<Prediction> predictions;
    };
    void drawTimeline(const Frame& f);
    void drawTable();
    std::filesystem::path sessionFolder() const;

    EditorContext& context_;
    bool recording_ = true;
    bool replay_ = false;
    int cursor_ = 0;
    float spanSeconds_ = 3.0f;
    uint32_t group_ = 0;
    uint64_t lastLogged_ = 0;
    NetTime lastInputTime_ = 0;
    std::vector<Resolution> resolutions_;
    std::vector<InputMark> inputs_;
    std::vector<Frame> frames_;
    std::string message_;
};

}  // namespace me::editor

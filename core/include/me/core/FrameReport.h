#pragma once
// Where the time of each frame went, from the performance statistics (Performance.h): what an average hides. The game
// client's F3 graphs (me/render/FrameGraphs.h) draw it, and it says in words what the frame rate is limited by.
//
//   perf::FrameParts parts[240];
//   const uint32_t n = perf::frameParts(parts);
//   const perf::FrameReport report = perf::frameReport({parts, n});
//
// On the CPU a frame is game + draw + the waits. On the GPU it is scene + UI + idle, from the end of the frame before to
// its own end; over many frames both are the same length.
#include <cstdint>
#include <span>
#include <string>

namespace me::perf {

/// One frame in milliseconds.
struct FrameParts {
    float game = 0;         ///< the main thread without drawing: the game's code, the network, the engine
    float draw = 0;         ///< recording and submitting the picture
    float waitGpu = 0;      ///< waiting for the GPU (also the sleep before the input is read)
    float waitDisplay = 0;  ///< waiting for an image of the window, presenting
    float waitLimit = 0;    ///< the frame rate limit
    float gpuScene = 0;     ///< the GPU's work without the UI (0: not measured)
    float gpuUi = 0;        ///< the pass on the window's image
    float gpuIdle = 0;      ///< nothing to do for this process
    float motionError = 0;  ///< Stat::MotionError
    float present = 0;      ///< Stat::PresentInterval

    float cpu() const { return game + draw; }
    float waits() const { return waitGpu + waitDisplay + waitLimit; }
    float frame() const { return cpu() + waits(); }
    float gpu() const { return gpuScene + gpuUi; }
};

/// The newest frames there are GPU times for (oldest first), into `out`; returns how many. The last few frames are left
/// out: the GPU is not done with them.
uint32_t frameParts(std::span<FrameParts> out);

/// What keeps the frame rate from being higher.
enum class FrameLimit : uint8_t {
    Unknown,    ///< no frames, or none of the below for sure
    Gpu,        ///< the GPU works all the time
    Cpu,        ///< the main thread works all the time
    Display,    ///< V-Sync, or the window's images
    FrameRate,  ///< the frame rate limit
    Neither,    ///< the GPU stands idle while the main thread waits: time is lost between them
};

/// What a number of frames have in common.
struct FrameReport {
    uint32_t frames = 0;
    FrameParts average;
    float frameMs = 0, longestMs = 0;
    float unevenMs = 0;        ///< how much a frame's time differs from the one before, on average
    float presentUnevenMs = 0; ///< the same for the time between two presents: pictures that come in pairs
    float motionMs = 0;        ///< the size of the motion error, on average
    float motionMostMs = 0;    ///< and at most
    bool gpuTimed = false;     ///< whether there are GPU times
    FrameLimit limit = FrameLimit::Unknown;
};
FrameReport frameReport(std::span<const FrameParts> frames);
/// A sentence about it: "Limit: the graphics card, busy 16.6 of 17.0 ms".
std::string frameLimitText(const FrameReport& report);

}  // namespace me::perf

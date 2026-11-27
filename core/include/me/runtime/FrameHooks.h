#pragma once
// What a package does once per frame of a process that shows a game, however many worlds the process runs: the
// audio engine hands 3D positions to its spatializer once, not once per client world. The process's frame
// (me/render/ClientFrame.h: the game client, the editor) calls it after the game's code and the worlds' systems
// ran. A package implements it next to Package:
//
//   class AudioPackage final : public Package, public FrameHooks {
//       void onFrameUpdated(float) override { audio::AudioEngine::instance().update(); }
//   };
//
// Code that runs worlds without such a frame (tests, tools) calls nothing: packages keep working there the way
// their systems drive them.
namespace me {

class FrameHooks {
public:
    virtual ~FrameHooks() = default;
    // Once a frame, after the worlds were updated. dt: seconds since the frame before.
    virtual void onFrameUpdated(float /*dt*/) {}
};

}  // namespace me

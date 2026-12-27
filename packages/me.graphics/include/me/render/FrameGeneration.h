#pragma once
// Frame generation: extra frames between the drawn ones, made from their motion vectors and depth by a graphics card
// vendor's library (DLSS Frame Generation, FSR Frame Generation, XeSS Frame Generation; docs/design/upscaling.md).
//
// A package registers a FrameGenerator while it is loaded. Whoever draws the game asks for one every frame
// (FrameGeneration::request); the Vulkan backend then makes the window's swapchain through it (VulkanAddon.h), the
// renderer hands it the frame's images (prepare) and the generator presents the drawn frame and the generated ones.
// A frame nobody prepared (a menu, a loading screen, a split screen) is presented as it is.
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "me/render/TemporalFrame.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

/// The points of a frame that latency reduction (NVIDIA Reflex, Intel XeLL, AMD Anti-Lag) is told about.
enum class FrameMarker : uint8_t {
    FrameStart,         ///< before the player's input is read: the generator may wait here to lower latency
    SimulationStart,
    SimulationEnd,
    RenderSubmitStart,
    RenderSubmitEnd,
    PresentStart,
    PresentEnd,
};

class FrameGenerator {
public:
    virtual ~FrameGenerator() = default;
    virtual const char* id() const = 0;    ///< "dlss", "fsr", "xess": what settings store
    virtual const char* name() const = 0;  ///< "DLSS Frame Generation"
    /// Whether it runs on this device. When not, `reason` says why in words a player understands.
    virtual bool available(rhi::Device& device, std::string* reason) = 0;
    /// How many frames it can put between two drawn ones on this device (1: twice the frame rate).
    virtual uint32_t maxFrames(rhi::Device& /*device*/) { return 1; }
    /// Records what it needs of the finished view (between render passes); the frame presented next gets `frames` new
    /// frames before it. Called at most once a frame, only while this generator owns the window's swapchain.
    virtual void prepare(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame, uint32_t frames) = 0;
    virtual void marker(FrameMarker /*marker*/, uint64_t /*frame*/) {}
    /// The part the Vulkan backend talks to (VulkanAddon.h); null: it cannot present on Vulkan.
    virtual class VulkanFrameGenerator* vulkan() { return nullptr; }
};

/// The frame generators of the loaded packages and the one in use. Main thread only.
class FrameGeneration {
public:
    static FrameGeneration& instance();

    void add(FrameGenerator* generator);  ///< replaces one with the same id
    void remove(FrameGenerator* generator);
    const std::vector<FrameGenerator*>& generators() const { return generators_; }
    FrameGenerator* find(std::string_view id) const;

    /// What the next frame should be shown with: called every frame by whoever draws the game (a frame without a call
    /// keeps the last request; stop() ends it). `id`: a generator, or "auto": the one of `preferred` (the upscaler's
    /// vendor) when it is available, else the first available one. A named one that cannot run is "auto". frames 0: off.
    void request(rhi::Device& device, std::string_view id, std::string_view preferred, uint32_t frames);
    void stop() { requested_ = nullptr; frames_ = 0; }
    /// What the swapchain should be made with. The graphics backend reads it when it begins a frame.
    FrameGenerator* requested() const { return requested_; }

    /// The generator the window's swapchain was made with (set by the graphics backend; null: none).
    FrameGenerator* active() const { return active_; }
    void setActive(FrameGenerator* generator) { active_ = generator; }
    /// The generator could not make a swapchain: not asked again until the choice changes.
    void failed(FrameGenerator* generator, const std::string& why);
    /// The window's images change their kind (HDR): what failed may be asked again.
    void retry() { failed_ = nullptr; }
    const std::string& failure() const { return failure_; }

    /// Frames to generate for the frame being drawn: 0 when the active generator is not the requested one.
    uint32_t frames() const { return active_ && active_ == requested_ ? frames_ : 0; }
    /// Said by the active generator while it presents: how many pictures its library sent to the display since it was
    /// last asked (drawn and generated ones). Not said: the drawn one.
    void shown(uint32_t pictures);
    /// The pictures of the frame that was just presented, counted once (AppWindow: Stat::ShownFps).
    uint32_t takeShown();

    /// Marks points of the frame for the active generator (nothing without one).
    void marker(FrameMarker m, uint64_t frame) {
        if (active_) active_->marker(m, frame);
    }

private:
    std::vector<FrameGenerator*> generators_;
    FrameGenerator* requested_ = nullptr;
    FrameGenerator* active_ = nullptr;
    FrameGenerator* failed_ = nullptr;
    uint32_t frames_ = 0;
    std::string failure_;
    uint32_t shown_ = 0;
    bool counted_ = false;  // the generator said how many
};

}  // namespace me::render

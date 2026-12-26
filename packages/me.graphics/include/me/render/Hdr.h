#pragma once
// HDR on the display (docs/design/hdr-output.md): what the game asks for, what the window's display offers, what comes of
// both, and the pass that turns the finished frame into the swapchain's encoding.
//
// The frame of an HDR window is put together in an RGBA16F picture of sRGB-encoded values that go on above 1, where 1 is
// the UI's white. The UI blends over the scene there with the same numbers as on an SDR window; only DisplayPass knows
// about nits. Without HDR none of this exists: the UI is drawn on the swapchain image as before.
#include <cstdint>
#include <string>
#include <string_view>

#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

/// What HDR output the window should have.
enum class HdrOutput : uint8_t {
    Off,
    Auto,      ///< the encoding that suits the system (HDR10; macOS: scRGB), when display and driver have one
    Hdr10,     ///< 10 bits, Rec.2020, PQ
    ScRgb,     ///< half floats, linear, 1 = 80 nits
    /// The HDR path on an SDR window: what a display without HDR shows of it, everything above white cut off (development).
    Simulate,
};
const char* hdrOutputName(HdrOutput output);  ///< "off", "auto", "hdr10", "scrgb", "simulate"
bool hdrOutputFromName(std::string_view name, HdrOutput& out);  ///< also "on" (auto)

/// A test picture for setting the peak brightness: a field as bright as the signal can say with a square of the set peak
/// in it. The square disappears where the display cannot get any brighter. In parts of the window, 0..1, y down.
struct HdrTestPattern {
    bool on = false;
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;
    bool operator==(const HdrTestPattern&) const = default;
};

/// What the game or the player wants. Brightness in nits (cd/m2); 0 = follow the display.
struct HdrRequest {
    HdrOutput output = HdrOutput::Off;
    float paperWhite = 0.0f;  ///< a white sheet of paper in the scene (what 1.0 is without HDR); 0: the system's white
    float peak = 0.0f;        ///< the brightest highlights; 0: what the display reports
    float uiWhite = 0.0f;     ///< white of the UI; 0: as paperWhite
    HdrTestPattern pattern;
    bool operator==(const HdrRequest&) const = default;
};

/// What the system says about the display the window is on.
struct HdrDisplay {
    bool enabled = false;       ///< the display shows more than SDR white now
    float white = 80.0f;        ///< SDR white on it, in the nits of the window's encoding
    float peak = 0.0f;          ///< its brightest, 0: unknown
    bool operator==(const HdrDisplay&) const = default;
};
/// SDL's numbers for a window (SDR white level in scRGB units, headroom above it) as nits. Systems mean different things
/// by them: Windows scRGB units (1 = 80 nits); Wayland's encodings have white at 203 nits, whatever the display makes of
/// it; macOS gives white as 1 in scRGB and as 100 nits in HDR10. `videoDriver`: SDL_GetCurrentVideoDriver().
HdrDisplay hdrDisplay(std::string_view videoDriver, HdrOutput encoding, bool enabled, float sdrWhiteLevel, float headroom);

/// What the window does now.
struct HdrState {
    bool available = false;  ///< display, driver and graphics API can
    bool active = false;     ///< the frame being drawn is HDR
    HdrOutput output = HdrOutput::Off;  ///< the encoding (Hdr10, ScRgb or Simulate) while active
    std::string reason;      ///< why not available, in words a player understands
    HdrDisplay display;
    // resolved: what is drawn with, in nits
    float paperWhite = 80.0f, peak = 80.0f, uiWhite = 80.0f;
    /// While active: of a picture in the display's encoding for frame generation, the swapchain's (Simulate: RGBA8).
    rhi::Format format = rhi::Format::Undefined;
    HdrTestPattern pattern;

    /// The brightest value of the scene's picture relative to paper white (at least 1).
    float headroom() const { return paperWhite > 0.0f && peak > paperWhite ? peak / paperWhite : 1.0f; }
    /// From the scene's picture (1 = paper white) to the frame's (1 = the UI's white).
    float sceneScale() const { return uiWhite > 0.0f ? paperWhite / uiWhite : 1.0f; }
};
/// Fills the resolved values: the request where it says something, the display elsewhere, 1000 nits for an unknown peak.
void resolveHdr(const HdrRequest& request, const HdrDisplay& display, HdrState& state);

/// The PQ curve (SMPTE ST 2084): nits (0..10000) to the signal (0..1) and back. As in shaders/display.slang.
float pqFromNits(float nits);
float nitsFromPq(float signal);

/// From the frame (RGBA16F, sRGB-encoded, 1 = the UI's white) to the display's encoding, as a full-screen draw.
class DisplayPass {
public:
    DisplayPass() = default;
    ~DisplayPass() { shutdown(); }
    DisplayPass(const DisplayPass&) = delete;
    DisplayPass& operator=(const DisplayPass&) = delete;

    /// False (with `error`) when the shader is missing (display.vsDisplay / psDisplay in `shaderDirectory`).
    bool init(rhi::Device& device, const std::string& shaderDirectory, std::string* error);
    void shutdown();
    explicit operator bool() const { return device_ != nullptr; }

    /// Makes the pipeline for a format now (else at the first draw).
    bool prepare(rhi::Format format);
    /// The render pass and the draw: `source` in ShaderReadOnly, `target` in ColorAttachment. `pattern`: with the
    /// calibration's test picture (not for pictures that only frame generation sees).
    bool record(rhi::CommandList& cmd, rhi::TextureView source, rhi::TextureView target, rhi::Format format, uint32_t width, uint32_t height,
                const HdrState& state, bool pattern);
    /// Inside a render pass of the caller (the render graph's).
    bool draw(rhi::CommandList& cmd, rhi::TextureView source, rhi::Format format, uint32_t width, uint32_t height, const HdrState& state, bool pattern);

private:
    rhi::ResourceSet set(rhi::TextureView source);

    rhi::Device* device_ = nullptr;
    rhi::ShaderModule vertex_, fragment_;
    rhi::Sampler sampler_;
    rhi::ResourceSetLayout setLayout_;
    rhi::PipelineLayout layout_;
    struct Made {
        rhi::Format format = rhi::Format::Undefined;
        rhi::Pipeline pipeline;
    };
    Made made_[3];
    static constexpr uint32_t kFrames = rhi::Device::kFramesInFlight + 1;  // sets of frames the GPU may still draw
    rhi::ResourceSetPool pools_[kFrames];
    uint32_t used_[kFrames] = {};
    uint64_t frames_[kFrames] = {};
};

}  // namespace me::render

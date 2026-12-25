#pragma once
// Temporal upscalers of the graphics card vendors (NVIDIA DLSS, AMD FSR, Intel XeSS; docs/design/upscaling.md): the scene is
// drawn smaller, with a jitter, and the upscaler makes the full picture of it and the frames before, in the place of the
// engine's temporal anti-aliasing (before the lens effects, bloom and tonemapping).
//
// A package registers an Upscaler while it is loaded. The game's quality level names one (QualityLevel::upscaler) or "auto".
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "me/render/TemporalFrame.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class Upscaler {
public:
    virtual ~Upscaler() = default;
    virtual const char* id() const = 0;    ///< "dlss", "fsr", "xess": what settings store
    virtual const char* name() const = 0;  ///< "NVIDIA DLSS"
    /// Whether it runs on this device. When not, `reason` says why in words a player understands. Asked often: remember it.
    virtual bool available(rhi::Device& device, std::string* reason) = 0;
    /// For "auto": the available one with the highest number is taken (3: made for this graphics card, 2: good on every
    /// card, 1: runs).
    virtual int preference(rhi::Device& /*device*/) { return 1; }
    /// How many jitter positions one round has when the output is `ratio` times as wide as the picture drawn.
    virtual uint32_t jitterPhases(float ratio) const;
    /// What is added to the mip level of material textures when the picture is drawn at `scale` of the output's width:
    /// textures as sharp as in the full picture.
    virtual float mipBias(float scale) const;
    /// Before the view is drawn: makes what it needs for these sizes (`frame` has the view, the sizes and nothing of the
    /// images). False: it cannot, and the engine's anti-aliasing scales this view up.
    virtual bool prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) = 0;
    /// Records the upscaling (between render passes). It may change every state of the command buffer.
    virtual void record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) = 0;
    /// The view is gone, or something else draws it now: frees what was kept for it, once the GPU is done with it.
    virtual void dropView(rhi::Device& /*device*/, uint32_t /*view*/) {}
};

/// The upscalers of the loaded packages. Main thread only.
class Upscalers {
public:
    static Upscalers& instance();
    void add(Upscaler* upscaler);  ///< replaces one with the same id
    void remove(Upscaler* upscaler);
    const std::vector<Upscaler*>& all() const { return all_; }
    Upscaler* find(std::string_view id) const;
    /// The one to draw with: the named one when it runs on this device, else (and for "auto") the best that does; null: none
    /// does, or `id` is empty.
    Upscaler* choose(rhi::Device& device, std::string_view id) const;
    uint32_t version() const { return version_; }  ///< changes with add() and remove()

private:
    std::vector<Upscaler*> all_;
    uint32_t version_ = 1;
};

}  // namespace me::render

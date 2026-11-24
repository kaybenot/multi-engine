#pragma once
// A view of any texture for debugging tools (the Frame Debugger): a GPU pass turns the texture - any
// format, a layer / cube face / 3D slice, a mip, an MSAA sample or their average - into an RGBA8
// image to show (ImGui), in the mode its visualization hint asks for (rhi::VisualizeHint: depth,
// normals, motion vectors, SH, tile atlas, ...), with a value range, exposure and channel selection.
// The exact value of one texel (the pixel under the cursor) comes back to the CPU a few frames later.
//
//   TexturePreview preview;
//   preview.init(device, shaderDirectory, &error);
//   // every frame, outside render passes:
//   TexturePreview::Params p;
//   p.mode = desc.visualize;
//   p.probeX = x; p.probeY = y;
//   rhi::TextureView image = preview.record(cmd, frameIndex, texture, desc, p);  // show it with ImGui
//   float value[4];
//   if (preview.probe(value)) ...;
//
// Nothing in it knows any particular pass or texture: the mode comes from the texture.
#include <cstdint>
#include <string>
#include <unordered_map>

#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class TexturePreview {
public:
    struct Params {
        uint32_t mip = 0;
        uint32_t layer = 0;              ///< array layer, cube face (0..5) or 3D slice
        uint32_t sample = UINT32_MAX;    ///< MSAA: the sample shown, UINT32_MAX = their average
        float min = 0.0f, max = 1.0f;    ///< values mapped to black..white
        float exposure = 0.0f;           ///< stops (HDR color, plain values)
        float motionScale = 20.0f;       ///< motion vectors: length (screen fraction) shown at full brightness
        bool channels[4] = {true, true, true, false};
        rhi::VisualizeHint mode = rhi::VisualizeHint::None;
        bool srgb = true;                ///< plain color: encode for display (data modes never are)
        int probeX = -1, probeY = -1;    ///< texel (in the mip) whose exact value is read back; -1 = none
        uint32_t tileSize = 0;           ///< TileAtlas: the grid's cell size in texels (0 = no grid)
        uint32_t width = 0, height = 0;  ///< output size; 0 = the mip's size (at most 2048)
    };

    TexturePreview() = default;
    ~TexturePreview() { shutdown(); }
    TexturePreview(const TexturePreview&) = delete;
    TexturePreview& operator=(const TexturePreview&) = delete;

    bool init(rhi::Device& device, const std::string& shaderDirectory, std::string* error);
    void shutdown();
    bool ready() const { return device_ != nullptr; }

    /// Records the conversion into `cmd` (outside render passes); the texture must be readable in
    /// shaders (ShaderReadOnly), as snapshots of a frame capture are. Returns the output image
    /// (ShaderReadOnly once the list ran), empty when the texture cannot be shown.
    rhi::TextureView record(rhi::CommandList& cmd, uint32_t frameIndex, rhi::Texture texture, const rhi::TextureDesc& desc, const Params& params);
    /// The absolute difference of two textures of the same size and kind (2D / arrays): red where
    /// they differ, black where they are the same. `params.max` is the difference shown at full red.
    rhi::TextureView recordDifference(rhi::CommandList& cmd, uint32_t frameIndex, rhi::Texture a, const rhi::TextureDesc& descA, rhi::Texture b,
                                      const rhi::TextureDesc& descB, const Params& params);
    /// The raw value of the probed texel (float; integer formats as floats), read back a frame or two
    /// after it was recorded. False until one arrived.
    bool probe(float out[4]) const;
    uint32_t outputWidth() const { return outWidth_; }
    uint32_t outputHeight() const { return outHeight_; }
    rhi::TextureView output() const { return outView_; }
    /// Forgets the views of a texture about to be destroyed (all: forgetAll). Views are also kept by
    /// the texture's identity (rhi::DebugRegistry serial): a texture destroyed without forget() is never
    /// shown again through its old view, even when a new texture gets the same handle (the stale view
    /// is dropped at the next record()).
    void forget(rhi::Texture texture);
    void forgetAll();
    /// Views kept for textures (tests, the stress test of the Frame Debugger).
    size_t viewCount() const { return views_.size(); }
    /// Kept views whose texture is gone or is now another object: 0 after every record().
    size_t staleViews() const;

private:
    rhi::TextureView sourceView(rhi::Texture texture, const rhi::TextureDesc& desc, int kind);
    void dropStaleViews();

    rhi::Device* device_ = nullptr;
    rhi::ResourceSetLayout setLayout_;
    rhi::PipelineLayout layout_;
    rhi::Pipeline pipelines_[5] = {};  // array, array uint, 3D, MS, difference
    rhi::TextureView recordImpl(rhi::CommandList& cmd, uint32_t frameIndex, rhi::Texture texture, const rhi::TextureDesc& desc, rhi::Texture other,
                                const Params& p);
    rhi::ResourceSetPool pools_[rhi::Device::kFramesInFlight] = {};
    uint64_t poolFrame_[rhi::Device::kFramesInFlight] = {};
    rhi::Texture out_;
    rhi::TextureView outView_;
    uint32_t outWidth_ = 0, outHeight_ = 0;
    rhi::Buffer probe_;
    rhi::Buffer readback_[rhi::Device::kFramesInFlight] = {};
    uint64_t probeFrame_[rhi::Device::kFramesInFlight] = {};  // frame number + 1 that wrote it (0 = none)
    mutable float probeValue_[4] = {};
    mutable bool probeValid_ = false;
    struct ViewKey {
        uint64_t texture;
        uint64_t serial;  // the texture's identity (handles are reused)
        int kind;
        bool operator==(const ViewKey&) const = default;
    };
    struct ViewKeyHash {
        size_t operator()(const ViewKey& k) const { return std::hash<uint64_t>()(k.texture ^ (k.serial * 0x9E3779B97F4A7C15ull)) ^ static_cast<size_t>(k.kind); }
    };
    std::unordered_map<ViewKey, rhi::TextureView, ViewKeyHash> views_;
};

}  // namespace me::render

#pragma once
// The textures of all materials in one array that shaders index per pixel (docs/design/draw-call-batching.md): a material
// keeps the places of its textures in its property block, so one draw can cover materials with different textures. Exists
// where the device has rhi::Caps::resourceTables; elsewhere every distinct group of textures is a resource set.
#include <cstdint>
#include <memory>
#include <vector>

#include "me/rhi/Rhi.h"

namespace me::render {

class TextureTable {
public:
    /// A texture as a material samples it. `serial` is the texture's identity (never used again, unlike the view's handle).
    struct Entry {
        uint64_t serial = 0;
        rhi::TextureView view;
        rhi::Sampler sampler;
    };

    TextureTable(rhi::Device& device, rhi::ResourceSetLayout layout);
    ~TextureTable();
    TextureTable(const TextureTable&) = delete;
    TextureTable& operator=(const TextureTable&) = delete;

    /// What place 0 holds: textures that found no room, and places nothing uses. To be called first.
    bool setFallback(const Entry& entry);
    /// The place of a texture (the same one for the same texture and sampler); each call wants one release(). The table grows
    /// when it is full; at the device's limit new textures get place 0 (said once).
    uint32_t acquire(const Entry& entry);
    /// The place is given to another texture once the GPU is done with the frames that may read it.
    void release(uint32_t place);
    /// A texture is about to be destroyed: its places show the fallback from now on (their users still release them).
    void forget(uint64_t serial);
    /// The set to bind. It changes when the table grows: ask after the frame's materials are prepared.
    rhi::ResourceSet set() const;

    struct Stats {
        uint32_t used = 0, capacity = 0;
    };
    Stats stats() const;

private:
    struct State;
    std::shared_ptr<State> state_;  // shared with the deferred releases
};

}  // namespace me::render

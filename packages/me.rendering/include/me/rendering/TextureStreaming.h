#pragma once
// Texture streaming as games and tools see it (docs/design/texture-streaming.md): the sharp levels of textures are loaded
// only for what is near or large on the screen, within a limit of memory. The renderer does it
// (me/render/SceneRenderer.h, setTextureStreaming); whoever draws the game's view says here how it goes.
#include <cstdint>

namespace me {

struct TextureStreamingInfo {
    bool active = false;        // textures are streamed
    /// Everything around the camera was looked at from where it is now, and no sharper level is on its way. False from a cut
    /// of the camera on (a new map, a jump) until then. What the memory limit does not allow is not waited for. Without
    /// streaming always true: textures are loaded whole. With `loadingAssets() == 0` a view is as sharp as it gets.
    bool sharp = true;
    uint32_t waiting = 0;       // textures that get sharper now
    uint32_t textures = 0;      // that are streamed
    uint64_t bytes = 0;         // of all textures on the GPU that come from files
    uint64_t limit = 0;         // bytes (0: none)
    uint64_t wanted = 0;        // bytes the picture would need without the limit
};

/// Of the game's view, as of its last frame. Main thread.
const TextureStreamingInfo& textureStreamingInfo();
void setTextureStreamingInfo(const TextureStreamingInfo& info);

/// The game's own choices (C#: GraphicsSettings), above the project's quality level. Negative: the level's.
struct TextureStreamingOverride {
    int32_t memoryMB = -1;
};
TextureStreamingOverride& textureStreamingOverride();

}  // namespace me

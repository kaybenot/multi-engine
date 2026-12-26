#include "me/rendering/TextureStreaming.h"

namespace me {

namespace {
TextureStreamingInfo g_info;
TextureStreamingOverride g_override;
}  // namespace

const TextureStreamingInfo& textureStreamingInfo() { return g_info; }
void setTextureStreamingInfo(const TextureStreamingInfo& info) { g_info = info; }
TextureStreamingOverride& textureStreamingOverride() { return g_override; }

}  // namespace me

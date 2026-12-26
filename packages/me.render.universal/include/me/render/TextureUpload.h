#pragma once
// Texture files (me/assets/Texture.h) as GPU textures: pictures, layers and cubes, in the format they are stored in.
#include "me/assets/Texture.h"
#include "me/rhi/Rhi.h"

namespace me::render {

/// The graphics format of a texture's texels.
rhi::Format gpuTextureFormat(TextureFormat format, bool srgb);

/// Which compressed textures a device samples (me::setBlockSupport: the others are unpacked while they load).
BlockSupport deviceBlockSupport(const rhi::Caps& caps);

/// Makes a GPU texture with every mip and layer of `data`, ready to be sampled in any shader stage (layers: 2D array,
/// cube: a cube map). Blocks the device cannot sample are unpacked here, on the calling thread: read files with
/// readTextureForDevice to have it done earlier. An empty handle when the data is broken or the memory ran out.
/// `usage`: what it is used for besides being sampled.
rhi::Texture createTexture(rhi::Device& device, const TextureData& data, const char* name = "Texture", rhi::TextureUsage usage = 0);

}  // namespace me::render

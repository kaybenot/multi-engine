#pragma once
// Open Image Denoise (Apache-2.0) as the denoiser of baked light: a network trained on lightmaps, on the processor.
#include <filesystem>

#include "me/lightbaking/Denoise.h"

namespace me::lightbaking {
/// The library in `folder` (bin/oidn/lib) is loaded at the first use: it is 50 MB that most runs of the editor do not need.
/// Empty when the folder has none (a platform without a build of it).
Denoiser oidnDenoiser(const std::filesystem::path& folder);
}

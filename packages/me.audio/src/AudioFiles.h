#pragma once
// Sound files through the engine's virtual file system (me/core/VirtualFiles.h): miniaudio reads loose files and
// files in a game build's content packages alike. The engine's resource manager (streamed sounds) and every decoder
// the package opens use it.
#include <filesystem>

#include <miniaudio.h>

namespace me::audio {

// The VFS miniaudio is given (ma_engine_config::pResourceManagerVFS, ma_decoder_init_vfs). Lives for the process.
ma_vfs* contentVfs();

// ma_decoder_init_vfs(_w) with contentVfs() and a path as the platform spells it.
ma_result initDecoder(const std::filesystem::path& file, const ma_decoder_config& config, ma_decoder& decoder);

}  // namespace me::audio

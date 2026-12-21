#include "AudioFiles.h"

#include <algorithm>
#include <memory>

#include "me/core/VirtualFiles.h"

namespace me::audio {
namespace fs = std::filesystem;

namespace {

struct OpenFile {
    std::unique_ptr<vfs::File> file;
    uint64_t cursor = 0;
};

ma_result openPath(const fs::path& path, ma_uint32 openMode, ma_vfs_file* out) {
    if (!out) return MA_INVALID_ARGS;
    *out = nullptr;
    if ((openMode & MA_OPEN_MODE_WRITE) != 0) return MA_NOT_IMPLEMENTED;  // reading only
    auto file = vfs::open(path);
    if (!file) return MA_DOES_NOT_EXIST;
    *out = new OpenFile{std::move(file), 0};
    return MA_SUCCESS;
}

ma_result onOpen(ma_vfs*, const char* path, ma_uint32 openMode, ma_vfs_file* out) {
    if (!path) return MA_INVALID_ARGS;
    // miniaudio's narrow paths are UTF-8 (the engine passes them so on every platform)
    return openPath(fs::path(std::u8string(reinterpret_cast<const char8_t*>(path))), openMode, out);
}

ma_result onOpenW(ma_vfs*, const wchar_t* path, ma_uint32 openMode, ma_vfs_file* out) {
    if (!path) return MA_INVALID_ARGS;
    return openPath(fs::path(path), openMode, out);
}

ma_result onClose(ma_vfs*, ma_vfs_file file) {
    delete static_cast<OpenFile*>(file);
    return MA_SUCCESS;
}

ma_result onRead(ma_vfs*, ma_vfs_file file, void* dst, size_t bytes, size_t* read) {
    auto* f = static_cast<OpenFile*>(file);
    if (!f) return MA_INVALID_ARGS;
    const size_t n = f->file->read(f->cursor, dst, bytes);
    f->cursor += n;
    if (read) *read = n;
    return n == 0 && bytes > 0 ? MA_AT_END : MA_SUCCESS;
}

ma_result onWrite(ma_vfs*, ma_vfs_file, const void*, size_t, size_t* written) {
    if (written) *written = 0;
    return MA_NOT_IMPLEMENTED;
}

ma_result onSeek(ma_vfs*, ma_vfs_file file, ma_int64 offset, ma_seek_origin origin) {
    auto* f = static_cast<OpenFile*>(file);
    if (!f) return MA_INVALID_ARGS;
    const int64_t size = static_cast<int64_t>(f->file->size());
    int64_t base = 0;
    if (origin == ma_seek_origin_current) base = static_cast<int64_t>(f->cursor);
    else if (origin == ma_seek_origin_end) base = size;
    const int64_t to = base + offset;
    if (to < 0 || to > size) return MA_BAD_SEEK;
    f->cursor = static_cast<uint64_t>(to);
    return MA_SUCCESS;
}

ma_result onTell(ma_vfs*, ma_vfs_file file, ma_int64* cursor) {
    auto* f = static_cast<OpenFile*>(file);
    if (!f || !cursor) return MA_INVALID_ARGS;
    *cursor = static_cast<ma_int64>(f->cursor);
    return MA_SUCCESS;
}

ma_result onInfo(ma_vfs*, ma_vfs_file file, ma_file_info* info) {
    auto* f = static_cast<OpenFile*>(file);
    if (!f || !info) return MA_INVALID_ARGS;
    info->sizeInBytes = f->file->size();
    return MA_SUCCESS;
}

ma_vfs_callbacks g_callbacks{onOpen, onOpenW, onClose, onRead, onWrite, onSeek, onTell, onInfo};

}  // namespace

ma_vfs* contentVfs() { return &g_callbacks; }

ma_result initDecoder(const fs::path& file, const ma_decoder_config& config, ma_decoder& decoder) {
#ifdef _WIN32
    return ma_decoder_init_vfs_w(contentVfs(), file.c_str(), &config, &decoder);
#else
    const std::u8string path = file.u8string();
    return ma_decoder_init_vfs(contentVfs(), reinterpret_cast<const char*>(path.c_str()), &config, &decoder);
#endif
}

}  // namespace me::audio

// The WebGPU backend's persistent pipeline cache (docs/design/pipeline-cache.md, "WebGPU"): Dawn keeps
// what it compiles (shaders translated from WGSL and compiled for D3D / Vulkan, the driver's pipeline
// caches) in blobs it asks the application to load and store (WGPUDawnCacheDeviceDescriptor). The
// backend keeps the blobs in memory and in one file per adapter, next to the Vulkan backend's:
//
//   webgpu-<vendor>-<device>-<adapter hash>-compat.pcache
//   = the header of me/rhi/PipelineCacheFile.h (backend 1) + the blobs:
//     u32 count, then per blob: u32 key size, u32 value size, key, value (little-endian)
//
// Dawn calls the callbacks from any thread (its own compile threads too): every access is locked.
// The file is read when the device is made, written after a warm-up, in the background when Dawn
// stored new blobs (at most every 30 s) and when the device closes. Browsers keep their own cache:
// nothing here runs there.
#include <cstring>
#include <filesystem>
#include <format>
#include <system_error>

#include "WebGpuDevice.h"
#include "me/core/EngineVersion.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/core/Version.h"

#ifndef __EMSCRIPTEN__
#include <dawn/dawn_version.h>

namespace me::webgpu {

namespace {

namespace pc = rhi::pipeline_cache;

std::string megabytes(uint64_t bytes) { return std::format("{:.1f} MB", double(bytes) / (1024.0 * 1024.0)); }

void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}
uint32_t get32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

}  // namespace

// ---------------------------------------------------------------------------- what the file is for

void WebGpuDevice::setCacheIdentity(uint32_t vendorId, uint32_t deviceId, const std::string& device, const std::string& driver,
                                    const std::string& architecture, int backendType) {
    pc::Identity id;
    id.backend = 1;
    id.tier = static_cast<uint8_t>(rhi::Tier::Compat);
    id.vendorId = vendorId;
    id.deviceId = deviceId;
    // WebGPU gives no driver version number: the driver's description ("D3D12 driver version 32.0.15.6094")
    id.driverVersion = fnv1a32(driver);
    // the adapter: its name, architecture and native API (one file per adapter and API)
    const uint64_t a = fnv1a64(std::format("{}|{}|{}", device, architecture, backendType));
    const uint64_t b = fnv1a64(std::format("{}|{}", driver, backendType));
    std::memcpy(id.uuid.data(), &a, 8);
    std::memcpy(id.uuid.data() + 8, &b, 8);
    // the engine and Dawn (what Dawn writes changes with its version)
#ifdef DAWN_VERSION
    id.engineHash = fnv1a64(std::format("{}|webgpu|{}", kEngineVersion, static_cast<unsigned long long>(DAWN_VERSION)));
#else
    id.engineHash = fnv1a64(std::format("{}|webgpu", kEngineVersion));
#endif
    id.contentHash = fnv1a64(cacheSettings_.contentVersion);
    std::lock_guard lock(cacheMutex_);
    cacheIdentity_ = id;
    // Dawn keeps the key apart from other applications' blobs and from other versions of this game
    cacheIsolationKey_ = std::format("multi-engine|{}|{}|{:04x}:{:04x}|{}", kEngineVersion, cacheSettings_.contentVersion, vendorId, deviceId, backendType);
}

// ---------------------------------------------------------------------------- Dawn's callbacks

size_t WebGpuDevice::loadBlob(size_t keySize, const uint8_t* key, size_t valueSize, uint8_t* value, void* userdata) {
    auto* self = static_cast<WebGpuDevice*>(userdata);
    const std::string k(reinterpret_cast<const char*>(key), keySize);
    std::lock_guard lock(self->cacheMutex_);
    const auto it = self->cacheBlobs_.find(k);
    if (it == self->cacheBlobs_.end()) {
        if (!value) self->blobMisses_.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    // Dawn asks for the size first (no buffer), then for the data
    if (value && valueSize >= it->second.data.size()) {
        std::memcpy(value, it->second.data.data(), it->second.data.size());
        it->second.used = true;
        self->blobHits_.fetch_add(1, std::memory_order_relaxed);
    }
    return it->second.data.size();
}

void WebGpuDevice::storeBlob(size_t keySize, const uint8_t* key, size_t valueSize, const uint8_t* value, void* userdata) {
    auto* self = static_cast<WebGpuDevice*>(userdata);
    std::string k(reinterpret_cast<const char*>(key), keySize);
    std::lock_guard lock(self->cacheMutex_);
    Blob& b = self->cacheBlobs_[std::move(k)];
    b.data.assign(value, value + valueSize);
    b.used = true;
    ++self->blobsSinceSave_;
    self->blobStores_.fetch_add(1, std::memory_order_relaxed);
}

void WebGpuDevice::chainCacheDescriptor(WGPUDeviceDescriptor& dd, WGPUDawnCacheDeviceDescriptor& cache) {
    cache = WGPU_DAWN_CACHE_DEVICE_DESCRIPTOR_INIT;
    {
        std::lock_guard lock(cacheMutex_);
        cache.isolationKey = WGPUStringView{cacheIsolationKey_.data(), cacheIsolationKey_.size()};
    }
    cache.dawnLoadCacheDataCallbackInfo.callback = [](size_t keySize, const uint8_t* key, size_t valueSize, uint8_t* value, void* u1, void*) {
        return loadBlob(keySize, key, valueSize, value, u1);
    };
    cache.dawnLoadCacheDataCallbackInfo.userdata1 = this;
    cache.dawnStoreCacheDataCallbackInfo.callback = [](size_t keySize, const uint8_t* key, size_t valueSize, const uint8_t* value, void* u1, void*) {
        storeBlob(keySize, key, valueSize, value, u1);
    };
    cache.dawnStoreCacheDataCallbackInfo.userdata1 = this;
    cache.chain.next = dd.nextInChain;
    dd.nextInChain = &cache.chain;
}

int8_t WebGpuDevice::blobOutcome(uint64_t hitsBefore, uint64_t storesBefore) const {
    // a pipeline whose compile stored a blob was compiled (at least partly) from scratch; one that only
    // loaded blobs came from the cache; neither: Dawn had it in memory or keeps nothing for it
    if (cachePath_.empty()) return -1;
    if (blobStores_.load(std::memory_order_relaxed) != storesBefore) return 0;
    if (blobHits_.load(std::memory_order_relaxed) != hitsBefore) return 1;
    return -1;
}

// ---------------------------------------------------------------------------- the file

void WebGpuDevice::loadPipelineCache() {
    pc::Identity id;
    {
        std::lock_guard lock(cacheMutex_);
        id = cacheIdentity_;
        cacheInfo_ = {};
        cacheInfo_.enabled = !cacheSettings_.directory.empty();
        cachePath_.clear();
        if (cacheInfo_.enabled) cachePath_ = pc::pathText(pc::utf8Path(cacheSettings_.directory) / pc::fileName(id));
        cacheInfo_.path = cachePath_;
    }
    std::vector<uint8_t> file;
    std::span<const uint8_t> data;
    pc::Verdict verdict = pc::Verdict::Missing;
    std::vector<std::pair<std::string, std::vector<uint8_t>>> blobs;
    if (!cachePath_.empty()) {
        ME_PROFILE_SCOPE("Pipeline cache: read");
        file = pc::readFile(cachePath_);
        verdict = pc::unpack(file, id, data);
        if (verdict == pc::Verdict::Ok) {
            // the blobs; anything that does not add up is a damaged file (an empty cache)
            const uint8_t* p = data.data();
            const uint8_t* end = p + data.size();
            uint32_t count = 0;
            bool ok = end - p >= 4;
            if (ok) count = get32(p), p += 4;
            for (uint32_t i = 0; ok && i < count; ++i) {
                if (end - p < 8) {
                    ok = false;
                    break;
                }
                const uint32_t keySize = get32(p), valueSize = get32(p + 4);
                p += 8;
                if (static_cast<uint64_t>(end - p) < uint64_t{keySize} + valueSize) {
                    ok = false;
                    break;
                }
                blobs.emplace_back(std::string(reinterpret_cast<const char*>(p), keySize), std::vector<uint8_t>(p + keySize, p + keySize + valueSize));
                p += keySize + valueSize;
            }
            if (!ok || p != end) {
                verdict = pc::Verdict::Damaged;
                blobs.clear();
            }
        }
    }
    std::lock_guard lock(cacheMutex_);
    // blobs made so far stay (the editor's next project: merged with its file)
    for (auto& [key, value] : blobs) cacheBlobs_.try_emplace(std::move(key), Blob{std::move(value), false});
    cacheInfo_.loaded = verdict == pc::Verdict::Ok;
    cacheInfo_.firstLaunch = !cacheInfo_.loaded;
    cacheInfo_.loadedBytes = cacheInfo_.loaded ? data.size() : 0;
    cacheInfo_.status = cacheInfo_.enabled ? (cacheInfo_.loaded ? std::format("loaded ({}, {} blobs)", megabytes(data.size()), blobs.size()) : pc::verdictText(verdict))
                                           : "off (in memory only)";
    lastCacheSave_ = std::chrono::steady_clock::now();
    blobsSinceSave_ = 0;
    if (cacheInfo_.enabled)
        logInfo("pipeline cache: {} ({}){}", cacheInfo_.status, cachePath_, cacheInfo_.firstLaunch ? ": pipelines are compiled from scratch" : "");
}

bool WebGpuDevice::writePipelineCache() {
    std::vector<uint8_t> data;
    std::string path;
    pc::Identity id;
    {
        std::lock_guard lock(cacheMutex_);
        if (cachePath_.empty()) return false;
        path = cachePath_;
        id = cacheIdentity_;
        blobsSinceSave_ = 0;  // blobs stored while this runs count for the next write
        // over the limit: the blobs this run did not use are left out first (unlike a VkPipelineCache,
        // blobs can be dropped one by one)
        uint64_t all = 0, used = 0;
        for (const auto& [key, blob] : cacheBlobs_) {
            all += 8 + key.size() + blob.data.size();
            if (blob.used) used += 8 + key.size() + blob.data.size();
        }
        const bool onlyUsed = all > cacheSettings_.maxBytes;
        if (onlyUsed && used > cacheSettings_.maxBytes) {
            std::error_code ec;
            std::filesystem::remove(pc::utf8Path(path), ec);
            logWarn("pipeline cache: {} is over the limit ({}): not written, the next start begins a new one", megabytes(used),
                    megabytes(cacheSettings_.maxBytes));
            return false;
        }
        data.reserve(4 + (onlyUsed ? used : all));
        uint32_t count = 0;
        put32(data, 0);
        for (const auto& [key, blob] : cacheBlobs_) {
            if (onlyUsed && !blob.used) continue;
            put32(data, static_cast<uint32_t>(key.size()));
            put32(data, static_cast<uint32_t>(blob.data.size()));
            data.insert(data.end(), key.begin(), key.end());
            data.insert(data.end(), blob.data.begin(), blob.data.end());
            ++count;
        }
        std::memcpy(data.data(), &count, 4);  // little-endian (every platform Dawn runs on)
        if (onlyUsed) std::erase_if(cacheBlobs_, [](const auto& kv) { return !kv.second.used; });
    }
    ME_PROFILE_SCOPE("Pipeline cache: write");
    std::string error;
    const bool ok = pc::writeAtomic(path, pc::pack(id, data), &error);
    std::lock_guard lock(cacheMutex_);
    if (!ok) {
        logWarn("pipeline cache: {}", error);
        return false;
    }
    cacheInfo_.savedBytes = data.size();
    ++cacheInfo_.saves;
    return true;
}

bool WebGpuDevice::savePipelineCache() {
    {
        std::lock_guard lock(cacheMutex_);
        lastCacheSave_ = std::chrono::steady_clock::now();
    }
    return writePipelineCache();
}

void WebGpuDevice::maybeSavePipelineCache() {
    // in the background, at most every 30 s, only when Dawn stored something new
    {
        std::lock_guard lock(cacheMutex_);
        if (cachePath_.empty() || blobsSinceSave_ == 0 || cacheSaveQueued_.load(std::memory_order_relaxed)) return;
        const auto now = std::chrono::steady_clock::now();
        if (now - lastCacheSave_ < std::chrono::seconds(30)) return;
        lastCacheSave_ = now;
    }
    cacheSaveQueued_ = true;
    queuePipelineTask([this] {
        writePipelineCache();
        cacheSaveQueued_ = false;
    });
}

void WebGpuDevice::clearPipelineCache() {
    while (cacheSaveQueued_.load()) waitPipelines(10.0);
    std::lock_guard lock(cacheMutex_);
    // what was compiled so far is not written back (Dawn still has it in memory this session); blobs
    // stored from here on are (the same as the Vulkan backend)
    cacheBlobs_.clear();
    blobsSinceSave_ = 0;
    if (cachePath_.empty()) return;
    std::error_code ec;
    std::filesystem::remove(pc::utf8Path(cachePath_), ec);
    logInfo("pipeline cache: {} deleted", cachePath_);
    cacheInfo_.loaded = false;
    cacheInfo_.status = "cleared (the next start compiles from scratch)";
}

void WebGpuDevice::setPipelineCacheDirectory(const std::string& directory, const std::string& contentVersion) {
    if (directory == cacheSettings_.directory && contentVersion == cacheSettings_.contentVersion) return;
    while (cacheSaveQueued_.load()) waitPipelines(10.0);  // a background write of the old file
    bool dirty = false;
    {
        std::lock_guard lock(cacheMutex_);
        dirty = blobsSinceSave_ > 0;
    }
    if (dirty) writePipelineCache();  // the old folder keeps what was made for it
    // the isolation key was given to Dawn with the device: a new game version only changes our header
    // (the file of the old version is not read)
    cacheSettings_.directory = directory;
    cacheSettings_.contentVersion = contentVersion;
    {
        std::lock_guard lock(cacheMutex_);
        cacheIdentity_.contentHash = fnv1a64(contentVersion);
    }
    loadPipelineCache();
}

rhi::PipelineCacheInfo WebGpuDevice::pipelineCacheInfo() const {
    std::lock_guard lock(cacheMutex_);
    return cacheInfo_;
}

void WebGpuDevice::closePipelineCache() {
    while (cacheSaveQueued_.load()) waitPipelines(10.0);
    stopPipelineThreads();
    bool dirty = false;
    {
        std::lock_guard lock(cacheMutex_);
        dirty = blobsSinceSave_ > 0 && !cachePath_.empty();
    }
    if (dirty) writePipelineCache();
}

}  // namespace me::webgpu

#endif  // !__EMSCRIPTEN__

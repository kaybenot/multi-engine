// The Vulkan backend's persistent pipeline cache (docs/design/pipeline-cache.md): one VkPipelineCache
// for every vkCreate*Pipelines, read from a file at start, written back after a warm-up, in the
// background when new pipelines were made and at exit.
#include <cstring>
#include <filesystem>
#include <format>
#include <system_error>

#include "me/core/EngineVersion.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/core/Version.h"
#include "me/render/VulkanContext.h"
#include "me/rhi/PipelineCacheFile.h"

namespace me::render {

namespace {

namespace pc = rhi::pipeline_cache;

std::string megabytes(uint64_t bytes) { return std::format("{:.1f} MB", double(bytes) / (1024.0 * 1024.0)); }

// The header Vulkan itself puts in front of the data (VkPipelineCacheHeaderVersionOne).
bool vulkanHeaderMatches(std::span<const uint8_t> data, const VkPhysicalDeviceProperties& props) {
    if (data.size() < 32) return false;
    uint32_t words[4];
    std::memcpy(words, data.data(), sizeof words);
    return words[0] >= 32 && words[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && words[2] == props.vendorID && words[3] == props.deviceID &&
           std::memcmp(data.data() + 16, props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

}  // namespace

pc::Identity VulkanContext::cacheIdentity() const {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu_, &props);
    pc::Identity id;
    id.backend = 0;
    id.tier = static_cast<uint8_t>(caps_.tier);
    id.vendorId = props.vendorID;
    id.deviceId = props.deviceID;
    id.driverVersion = props.driverVersion;
    std::memcpy(id.uuid.data(), props.pipelineCacheUUID, VK_UUID_SIZE);
    // what the engine puts into pipelines besides the shaders: its version, how passes are described
    id.engineHash = fnv1a64(std::format("{}|{}|vk", kEngineVersion, useDynamicRendering_ ? "dynamic" : "passes"));
    id.contentHash = fnv1a64(settings_.pipelineCache.contentVersion);
    return id;
}

void VulkanContext::loadPipelineCache() {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu_, &props);
    const pc::Identity id = cacheIdentity();

    std::vector<uint8_t> file;
    std::span<const uint8_t> data;
    pc::Verdict verdict = pc::Verdict::Missing;
    {
        std::lock_guard lock(cacheMutex_);
        cacheInfo_ = {};
        cacheInfo_.enabled = !settings_.pipelineCache.directory.empty();
        if (cacheInfo_.enabled) {
            cachePath_ = pc::pathText(pc::utf8Path(settings_.pipelineCache.directory) / pc::fileName(id));
            cacheInfo_.path = cachePath_;
        }
    }
    if (!cachePath_.empty()) {
        ME_PROFILE_SCOPE("Pipeline cache: read");
        file = pc::readFile(cachePath_);
        verdict = pc::unpack(file, id, data);
        if (verdict == pc::Verdict::Ok && !vulkanHeaderMatches(data, props)) verdict = pc::Verdict::OtherDriver;
    }
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if (verdict == pc::Verdict::Ok) {
        ci.initialDataSize = data.size();
        ci.pInitialData = data.data();
    }
    VkPipelineCache loaded = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(device_, &ci, nullptr, &loaded) != VK_SUCCESS && ci.initialDataSize) {
        verdict = pc::Verdict::Damaged;  // the driver refused the data: start empty
        ci.initialDataSize = 0;
        ci.pInitialData = nullptr;
        if (vkCreatePipelineCache(device_, &ci, nullptr, &loaded) != VK_SUCCESS) loaded = VK_NULL_HANDLE;
    }
    if (!pipelineCache_) {
        pipelineCache_ = loaded;
    } else if (loaded) {  // another folder while running (the editor's next project): merged into the one in use
        if (verdict == pc::Verdict::Ok) vkMergePipelineCaches(device_, pipelineCache_, 1, &loaded);
        vkDestroyPipelineCache(device_, loaded, nullptr);
    }
    std::lock_guard lock(cacheMutex_);
    cacheInfo_.loaded = verdict == pc::Verdict::Ok;
    cacheInfo_.firstLaunch = !cacheInfo_.loaded;
    cacheInfo_.loadedBytes = cacheInfo_.loaded ? data.size() : 0;
    cacheInfo_.status = cacheInfo_.enabled ? (cacheInfo_.loaded ? std::format("loaded ({})", megabytes(data.size())) : pc::verdictText(verdict))
                                           : "off (in memory only)";
    lastCacheSave_ = std::chrono::steady_clock::now();
    if (cacheInfo_.enabled)
        logInfo("pipeline cache: {} ({}){}", cacheInfo_.status, cachePath_, cacheInfo_.firstLaunch ? ": pipelines are compiled from scratch" : "");
}

bool VulkanContext::writePipelineCache() {
    if (!pipelineCache_ || cachePath_.empty()) return false;
    ME_PROFILE_SCOPE("Pipeline cache: write");
    markPipelineCacheSaved();  // pipelines made while this runs count for the next write
    size_t size = 0;
    if (vkGetPipelineCacheData(device_, pipelineCache_, &size, nullptr) != VK_SUCCESS) return false;
    std::vector<uint8_t> data(size);
    if (size && vkGetPipelineCacheData(device_, pipelineCache_, &size, data.data()) != VK_SUCCESS) return false;
    data.resize(size);
    if (size > settings_.pipelineCache.maxBytes) {
        // A VkPipelineCache cannot be trimmed: drop the file, the next run starts empty and keeps
        // only what it uses (docs/design/pipeline-cache.md, "Limit rozmiaru").
        std::error_code ec;
        std::filesystem::remove(pc::utf8Path(cachePath_), ec);
        logWarn("pipeline cache: {} is over the limit ({}): not written, the next start begins a new one", megabytes(size),
                megabytes(settings_.pipelineCache.maxBytes));
        return false;
    }
    const pc::Identity id = cacheIdentity();
    std::string error;
    const bool ok = pc::writeAtomic(cachePath_, pc::pack(id, data), &error);
    std::lock_guard lock(cacheMutex_);
    if (!ok) {
        logWarn("pipeline cache: {}", error);
        return false;
    }
    cacheInfo_.savedBytes = size;
    ++cacheInfo_.saves;
    return true;
}

bool VulkanContext::savePipelineCache() {
    lastCacheSave_ = std::chrono::steady_clock::now();
    return writePipelineCache();
}

void VulkanContext::maybeSavePipelineCache() {
    // in the background, at most every 30 s, only when something new was compiled
    if (cachePath_.empty() || cacheSaveQueued_.load(std::memory_order_relaxed)) return;
    const auto now = std::chrono::steady_clock::now();
    if (now - lastCacheSave_ < std::chrono::seconds(30) || pipelinesSinceSave() == 0) return;
    lastCacheSave_ = now;
    cacheSaveQueued_ = true;
    queuePipelineTask([this] {
        writePipelineCache();
        cacheSaveQueued_ = false;
    });
}

void VulkanContext::clearPipelineCache() {
    // a new, empty cache from here on: what was compiled so far is not written back
    waitPipelines();
    if (pipelineCache_) {
        VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        VkPipelineCache fresh = VK_NULL_HANDLE;
        if (vkCreatePipelineCache(device_, &ci, nullptr, &fresh) == VK_SUCCESS) {
            vkDestroyPipelineCache(device_, pipelineCache_, nullptr);
            pipelineCache_ = fresh;
        }
    }
    markPipelineCacheSaved();
    std::lock_guard lock(cacheMutex_);
    if (cachePath_.empty()) return;
    std::error_code ec;
    std::filesystem::remove(pc::utf8Path(cachePath_), ec);
    cacheInfo_.loaded = false;
    cacheInfo_.status = "cleared (the next start compiles from scratch)";
    logInfo("pipeline cache: {} deleted", cachePath_);
}

void VulkanContext::setPipelineCacheDirectory(const std::string& directory, const std::string& contentVersion) {
    if (directory == settings_.pipelineCache.directory && contentVersion == settings_.pipelineCache.contentVersion) return;
    waitPipelines();
    while (cacheSaveQueued_.load()) waitPipelines(10.0);  // a background write of the old file
    if (pipelinesSinceSave() > 0) writePipelineCache();  // the old folder keeps what was made for it
    settings_.pipelineCache.directory = directory;
    settings_.pipelineCache.contentVersion = contentVersion;
    cachePath_.clear();
    loadPipelineCache();
    markPipelineCacheSaved();
}

rhi::PipelineCacheInfo VulkanContext::pipelineCacheInfo() const {
    std::lock_guard lock(cacheMutex_);
    return cacheInfo_;
}

}  // namespace me::render

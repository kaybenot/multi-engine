#pragma once
// NVIDIA Streamline (third_party/streamline has its headers, MIT): the library between the program and Vulkan through which
// a game uses DLSS, DLSS Frame Generation and Reflex. The libraries are vendor files of the package (package.json): NVIDIA
// lets a game carry them, not the engine hand them out.
#include <string>
#include <vector>

#include <volk.h>

#ifdef _MSC_VER
#pragma warning(push, 0)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wattributes"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <cassert>
#include <sl.h>
#include <sl_dlss.h>
#include <sl_dlss_g.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
#ifdef _MSC_VER
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif

#include "me/render/TemporalFrame.h"
#include "me/render/VulkanContext.h"

namespace me::render::dlss {

inline constexpr const char* kPackage = "me.upscaling.dlss";
inline constexpr const char* kSdkVersion = "2.14.16";  // package.json "vendorFiles"

/// The libraries it needs, the one that stands between the program and Vulkan first.
const std::vector<std::string>& files();

/// Streamline in this process. It has to be there before Vulkan is (start(), from VulkanAddon::vulkanLibrary): when it is
/// not, DLSS works after the next start.
class Streamline {
public:
    static Streamline& instance();

    /// Loads and starts it; returns the library Vulkan goes through. Empty: no NVIDIA driver, or no files (see why()).
    std::string start();
    void deviceCreated(VulkanContext& context);
    void stop();  // before the Vulkan device goes
    bool running() const { return running_; }
    const std::string& why() const { return why_; }

    /// Whether a feature runs on this graphics card; `reason` in words for the player.
    bool supported(VulkanContext& context, sl::Feature feature, std::string* reason);
    sl::FrameToken* token(uint64_t frame);
    /// The camera of a frame, once per frame and viewport.
    void setConstants(const TemporalFrame& frame, const sl::ViewportHandle& viewport);

    // Streamline's functions; the features' own are there while the feature is loaded.
    PFun_slInit* slInit = nullptr;
    PFun_slShutdown* slShutdown = nullptr;
    PFun_slIsFeatureSupported* slIsFeatureSupported = nullptr;
    PFun_slSetFeatureLoaded* slSetFeatureLoaded = nullptr;
    PFun_slEvaluateFeature* slEvaluateFeature = nullptr;
    PFun_slFreeResources* slFreeResources = nullptr;
    PFun_slSetTagForFrame* slSetTagForFrame = nullptr;
    PFun_slSetConstants* slSetConstants = nullptr;
    PFun_slGetFeatureFunction* slGetFeatureFunction = nullptr;
    PFun_slGetNewFrameToken* slGetNewFrameToken = nullptr;

    template <class F>
    bool feature(sl::Feature id, const char* name, F*& out) {
        void* f = nullptr;
        if (!running_ || slGetFeatureFunction(id, name, f) != sl::Result::eOk || !f) return false;
        out = reinterpret_cast<F*>(f);
        return true;
    }

private:
    bool running_ = false;
    std::string why_ = "NVIDIA's DLSS files are not installed";
};

/// A texture of the renderer; `aspect` is that of its view.
sl::Resource resource(const VulkanContext& context, const FrameImage& image, VkImageLayout layout);
sl::float4x4 matrix(const Mat4& m);  ///< ours (columns, clip = m * v) as theirs (rows, clip = v * m)
/// Says what went wrong, once for the same problem in a row.
void report(const char* what, sl::Result result);
const char* resultText(sl::Result result);

}  // namespace me::render::dlss

#pragma once
// Downloads the vendor files of a package (me/packages/VendorFiles.h: DLSS, FSR, XeSS) into the user's cache, after whoever
// uses the editor accepted the vendor's license: once per computer, every project and engine version finds them there.
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "me/packages/VendorFiles.h"

namespace me::editor {

class VendorInstall {
public:
    VendorInstall() = default;
    ~VendorInstall() { wait(); }
    VendorInstall(const VendorInstall&) = delete;
    VendorInstall& operator=(const VendorInstall&) = delete;

    /// Starts the download (only after the license was accepted). False: another one is running.
    bool start(const std::string& packageId, const VendorFiles& files);
    bool running() const { return state_ == 1; }
    const std::string& packageId() const { return id_; }
    float progress() const;  // 0..1
    /// True once, when a download ended; `status` says how. Main thread.
    bool finished(bool& ok, std::string& status);
    void wait();

    /// The work itself, on the calling thread: downloads into `folder`.part, checks every SHA-256, takes the files out of the
    /// archives and only then becomes `folder`. Error text; empty: done.
    static std::string install(const VendorFiles& files, const std::filesystem::path& folder, std::atomic<uint64_t>* doneBytes = nullptr,
                               std::filesystem::path* current = nullptr, std::mutex* mutex = nullptr);

private:
    std::thread thread_;
    std::atomic<int> state_{0};  // 0 idle, 1 downloading, 2 done
    std::atomic<uint64_t> doneBytes_{0};
    uint64_t totalBytes_ = 0;
    mutable std::mutex mutex_;
    std::filesystem::path current_;  // the file being downloaded: its size is the progress
    std::string id_, status_;
    bool ok_ = false;
};

struct EditorOptions;

/// Before the editor's window is made: finds the engine's packages and loads the libraries of those whose vendor files are
/// installed, because they take part in making the Vulkan device (me/render/VulkanAddon.h). The other packages load with
/// a project.
void loadGraphicsAddons(const EditorOptions& options);

/// Whether every file is on this computer.
bool vendorFilesInstalled(const std::string& packageId, const VendorFiles& files);

}  // namespace me::editor

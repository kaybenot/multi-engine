#pragma once
// Files a package needs that the engine may not ship: a graphics card vendor's libraries (DLSS, XeSS, FSR) under licenses
// that let a game carry them but not an engine hand them out. package.json names where the vendor publishes them
// ("vendorFiles"), whoever makes the game accepts the license and lets the Package Manager download them once per
// computer, and game builds take them along (docs/design/upscaling.md).
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me {

struct VendorDownload {
    std::string url;     // https only
    std::string sha256;  // of what the URL gives: anything else is not installed
    uint64_t size = 0;   // bytes, for the progress and the question before it
    /// What is kept of it: (path in the archive, file name). One entry without a path in the archive: the download itself.
    std::vector<std::pair<std::string, std::string>> files;
    bool archive = false;  // a .zip
};

struct VendorFiles {
    std::string name;      // "NVIDIA Streamline and DLSS"
    std::string version;   // of the vendor's SDK, what the package was written for
    std::string license;   // URL of the license whoever makes the game accepts
    std::string terms;     // what it asks for, in short ("Games must show NVIDIA's notice ...")
    std::vector<std::string> platforms;  // as PackageManifest::platforms; empty: everywhere
    std::vector<VendorDownload> downloads;

    bool empty() const { return downloads.empty(); }
    bool runsOn(std::string_view platform) const;
    uint64_t downloadSize() const;
    std::vector<std::string> fileNames() const;

    /// Refuses what could write outside the folder or could not be checked (no https, no SHA-256, a file name with a path).
    static bool fromJson(const nlohmann::json& j, VendorFiles& out, std::string* error = nullptr);
    nlohmann::json toJson() const;
};

/// Where the Package Manager puts the files of a package: <user's cache>/MultiEngine/Vendor/<id>/<version>.
std::filesystem::path vendorInstallFolder(std::string_view packageId, std::string_view version);
/// The folder that has all `files`: $ME_VENDOR_DIR/<id>, next to the game (<exe>/Vendor/<id>), then vendorInstallFolder.
/// Empty: they are not on this computer (or ME_VENDOR_DIR=off: a program without them, to look for a problem).
std::filesystem::path findVendorFiles(std::string_view packageId, std::string_view version, const std::vector<std::string>& files);

}  // namespace me

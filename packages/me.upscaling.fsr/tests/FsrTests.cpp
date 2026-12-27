// Without a graphics card and without the vendor's files: the package's manifest fits its code (the version and the names
// of the files it loads), and the upscaler says why it cannot run instead of failing.
#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "FsrLibrary.h"
#include "me/packages/Package.h"
#include "me/packages/VendorFiles.h"

using namespace me;
using namespace me::render;

namespace {

int g_checks = 0, g_failed = 0;

void check(bool ok, const char* what, int line) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

void testManifest() {
    PackageManifest manifest;
    std::string error;
    CHECK(PackageManifest::load(ME_PACKAGE_FOLDER, manifest, &error));
    if (!error.empty()) std::printf("%s\n", error.c_str());
    CHECK(manifest.id == fsr::kPackage);
    CHECK(!manifest.enabledByDefault);
    const VendorFiles& vendor = manifest.vendorFiles;
    CHECK(vendor.version == fsr::kSdkVersion);
    CHECK(vendor.runsOn("windows") && !vendor.runsOn("linux"));
    CHECK(!vendor.terms.empty() && vendor.downloadSize() > 1000);
    const std::vector<std::string> names = vendor.fileNames();
    for (const std::string& file : fsr::files()) CHECK(std::find(names.begin(), names.end(), file) != names.end());
    for (const std::string& file : fsr::direct3DFiles()) CHECK(std::find(names.begin(), names.end(), file) != names.end());
    // the vendor's license comes along with its files
    CHECK(std::any_of(names.begin(), names.end(), [](const std::string& n) { return n.find("license") != std::string::npos; }));
}

#ifndef _WIN32
void testReason() {
    std::string why;
    CHECK(!fsr::library(&why));
    CHECK(why.find("Windows") != std::string::npos);
    CHECK(!fsr::installed());
    CHECK(!fsr::direct3DLibrary() && !fsr::direct3DInstalled());
}
#else
void testReason() {}
#endif

}  // namespace

int main() {
    testManifest();
    testReason();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

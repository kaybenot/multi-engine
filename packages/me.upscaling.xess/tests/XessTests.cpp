// Without a graphics card and without the vendor's files: the package's manifest fits its code (the version and the names
// of the files it loads), and the upscaler says why it cannot run instead of failing.
#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "XessUpscaler.h"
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
    CHECK(manifest.id == xess::kPackage);
    CHECK(!manifest.enabledByDefault);
    const VendorFiles& vendor = manifest.vendorFiles;
    CHECK(vendor.version == xess::kSdkVersion);
    CHECK(vendor.runsOn("windows") && !vendor.runsOn("linux"));
    CHECK(!vendor.terms.empty() && vendor.downloadSize() > 1000);
    const std::vector<std::string> names = vendor.fileNames();
    for (const std::string& file : xess::files()) CHECK(std::find(names.begin(), names.end(), file) != names.end());
    // the vendor's license comes along with its files
    CHECK(std::any_of(names.begin(), names.end(), [](const std::string& n) { return n.find("license") != std::string::npos; }));
}

// XeSS's answers for its quality settings, without XeSS: the factors of its guide, half the size to twice of it as limits.
xess_result_t inputResolution(xess_context_handle_t, const xess_2d_t* output, xess_quality_settings_t quality, xess_2d_t* optimal, xess_2d_t* least,
                              xess_2d_t* most) {
    static const float factors[] = {3.0f, 2.3f, 2.0f, 1.7f, 1.5f, 1.3f, 1.0f};
    const float f = factors[quality - XESS_QUALITY_SETTING_ULTRA_PERFORMANCE];
    *optimal = {static_cast<uint32_t>(output->x / f), static_cast<uint32_t>(output->y / f)};
    *least = {output->x / 3, output->y / 3};
    *most = *output;
    return XESS_RESULT_SUCCESS;
}

void testQuality() {
    xess::Library lib;
    lib.xessGetOptimalInputResolution = &inputResolution;
    const auto quality = [&](uint32_t w, uint32_t h) {
        xess_quality_settings_t q{};
        return xess::qualityFor(lib, nullptr, w, h, 1920, 1080, q) ? static_cast<int>(q) : 0;
    };
    CHECK(quality(1920, 1080) == XESS_QUALITY_SETTING_AA);
    CHECK(quality(1280, 720) == XESS_QUALITY_SETTING_ULTRA_QUALITY);
    CHECK(quality(960, 540) == XESS_QUALITY_SETTING_BALANCED);
    CHECK(quality(640, 360) == XESS_QUALITY_SETTING_ULTRA_PERFORMANCE);
    CHECK(quality(639, 359) == XESS_QUALITY_SETTING_ULTRA_PERFORMANCE);  // rounding
    CHECK(quality(400, 225) == 0);
    CHECK(quality(2560, 1440) == 0);
}

#ifndef _WIN32
void testReason() {
    std::string why;
    CHECK(!xess::library(&why));
    CHECK(why.find("Windows") != std::string::npos);
}
#else
void testReason() {}
#endif

}  // namespace

int main() {
    testManifest();
    testQuality();
    testReason();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

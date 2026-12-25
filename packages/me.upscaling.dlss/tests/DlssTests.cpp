// Without a graphics card and without the vendor's files: the package's manifest fits its code (the version and the names
// of the files it loads), and the upscaler says why it cannot run instead of failing.
#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "Streamline.h"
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
    CHECK(manifest.id == dlss::kPackage);
    CHECK(!manifest.enabledByDefault);
    const VendorFiles& vendor = manifest.vendorFiles;
    CHECK(vendor.version == dlss::kSdkVersion);
    CHECK(vendor.runsOn("windows") && !vendor.runsOn("linux"));
    CHECK(!vendor.terms.empty() && vendor.downloadSize() > 1000);
    const std::vector<std::string> names = vendor.fileNames();
    for (const std::string& file : dlss::files()) CHECK(std::find(names.begin(), names.end(), file) != names.end());
    // the vendor's license comes along with its files
    CHECK(std::any_of(names.begin(), names.end(), [](const std::string& n) { return n.find("license") != std::string::npos; }));
}

// Streamline multiplies rows by its matrices, the engine matrices by columns.
void testMatrix() {
    Mat4 move = Mat4::identity();
    move.m[3][0] = 5.0f;  // x + 5
    const sl::float4x4 m = dlss::matrix(move);
    CHECK(m[3].x == 5.0f && m[0].w == 0.0f && m[0].x == 1.0f);
}

#ifndef _WIN32
void testReason() {
    dlss::Streamline& streamline = dlss::Streamline::instance();
    CHECK(streamline.start().empty());
    CHECK(!streamline.running());
    CHECK(streamline.why().find("Windows") != std::string::npos);
    CHECK(streamline.token(1) == nullptr);
}
#else
void testReason() {}
#endif

}  // namespace

int main() {
    testManifest();
    testMatrix();
    testReason();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}

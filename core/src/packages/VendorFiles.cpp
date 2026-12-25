#include "me/packages/VendorFiles.h"

#include <algorithm>
#include <cstdlib>
#include <numeric>

#include <nlohmann/json.hpp>

#include "me/core/UserFolders.h"
#include "me/packages/Package.h"

namespace me {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

bool plainName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:*?\"<>|") == std::string::npos;
}

std::string text(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

}  // namespace

bool VendorFiles::runsOn(std::string_view platform) const {
    return platforms.empty() || std::find(platforms.begin(), platforms.end(), platform) != platforms.end();
}

uint64_t VendorFiles::downloadSize() const {
    return std::accumulate(downloads.begin(), downloads.end(), uint64_t{0}, [](uint64_t sum, const VendorDownload& d) { return sum + d.size; });
}

std::vector<std::string> VendorFiles::fileNames() const {
    std::vector<std::string> names;
    for (const VendorDownload& d : downloads)
        for (const auto& [from, name] : d.files) names.push_back(name);
    return names;
}

bool VendorFiles::fromJson(const json& j, VendorFiles& out, std::string* error) {
    out = {};
    auto fail = [&](const std::string& why) {
        if (error) *error = "\"vendorFiles\": " + why;
        out = {};
        return false;
    };
    if (!j.is_object()) return fail("must be an object");
    out.name = text(j, "name");
    out.version = text(j, "version");
    out.license = text(j, "license");
    out.terms = text(j, "terms");
    if (out.name.empty() || !plainName(out.version)) return fail("needs a \"name\" and a \"version\"");
    if (!out.license.starts_with("https://")) return fail("needs the \"license\"'s https address");
    if (const auto it = j.find("platforms"); it != j.end() && it->is_array())
        for (const json& p : *it)
            if (p.is_string()) out.platforms.push_back(p.get<std::string>());
    const auto downloads = j.find("downloads");
    if (downloads == j.end() || !downloads->is_array() || downloads->empty()) return fail("needs \"downloads\"");
    for (const json& d : *downloads) {
        if (!d.is_object()) return fail("a download must be an object");
        VendorDownload download;
        download.url = text(d, "url");
        download.sha256 = text(d, "sha256");
        if (const auto size = d.find("size"); size != d.end() && size->is_number_unsigned()) download.size = size->get<uint64_t>();
        // (it goes on a command line)
        if (!download.url.starts_with("https://") || download.url.find_first_of("\"' \\$`\n\r%") != std::string::npos) return fail("a download needs a plain https \"url\"");
        if (download.sha256.size() != 64 || download.sha256.find_first_not_of("0123456789abcdef") != std::string::npos)
            return fail("a download needs its \"sha256\" (64 small hexadecimal digits)");
        if (const std::string file = text(d, "file"); !file.empty()) {
            download.files.push_back({"", file});
        } else if (const auto files = d.find("files"); files != d.end() && files->is_object()) {
            download.archive = true;
            for (const auto& [from, name] : files->items()) download.files.push_back({from, name.is_string() ? name.get<std::string>() : ""});
        }
        if (download.files.empty()) return fail("a download needs \"file\" (its name) or \"files\" (of an archive: path in it -> name)");
        for (const auto& [from, name] : download.files)
            if (!plainName(name) || from.find("..") != std::string::npos || from.starts_with("/") || from.starts_with("-") || from.find_first_of("\"'\\$`\n\r%*?[") != std::string::npos)
                return fail("not a file name: " + name);
        out.downloads.push_back(std::move(download));
    }
    return true;
}

json VendorFiles::toJson() const {
    json list = json::array();
    for (const VendorDownload& d : downloads) {
        json one{{"url", d.url}, {"sha256", d.sha256}, {"size", d.size}};
        if (d.archive) {
            json files = json::object();
            for (const auto& [from, name] : d.files) files[from] = name;
            one["files"] = files;
        } else {
            one["file"] = d.files.empty() ? std::string() : d.files.front().second;
        }
        list.push_back(std::move(one));
    }
    json j{{"name", name}, {"version", version}, {"license", license}, {"terms", terms}, {"downloads", list}};
    if (!platforms.empty()) j["platforms"] = platforms;
    return j;
}

fs::path vendorInstallFolder(std::string_view packageId, std::string_view version) {
    const fs::path base = userCacheFolder("MultiEngine", "Vendor");
    return base.empty() ? base : base / fs::path(packageId) / fs::path(version);
}

fs::path findVendorFiles(std::string_view packageId, std::string_view version, const std::vector<std::string>& files) {
    std::vector<fs::path> folders;
#ifdef _WIN32
    const wchar_t* set = _wgetenv(L"ME_VENDOR_DIR");
    if (set && std::wstring_view(set) == L"off") return {};
    if (set && *set) folders.push_back(fs::path(set) / fs::path(packageId));
#else
    const char* set = std::getenv("ME_VENDOR_DIR");
    if (set && std::string_view(set) == "off") return {};
    if (set && *set) folders.push_back(fs::path(set) / fs::path(packageId));
#endif
    folders.push_back(native::executableDirectory() / "Vendor" / fs::path(packageId));
    folders.push_back(vendorInstallFolder(packageId, version));
    for (const fs::path& folder : folders) {
        std::error_code ec;
        if (!folder.empty() && !files.empty() && std::all_of(files.begin(), files.end(), [&](const std::string& f) { return fs::is_regular_file(folder / fs::path(f), ec); }))
            return folder;
    }
    return {};
}

}  // namespace me

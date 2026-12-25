#include "VendorInstall.h"

#include <algorithm>

#include "EditorOptions.h"
#include "me/core/Log.h"
#include "me/core/Sha256.h"
#include "me/editor/Git.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/packages/Package.h"
#include "me/packages/PackageRegistry.h"

namespace fs = std::filesystem;

namespace me::editor {

void loadGraphicsAddons(const EditorOptions& options) {
    PackageCatalog& catalog = PackageCatalog::instance();
    catalog.scanEngine(options.engineDir / "packages", options.binDir);
    for (const PackageManifest& m : catalog.packages()) {
        if (m.vendorFiles.empty() || !m.vendorFiles.runsOn(native::platformFamily()) || !vendorFilesInstalled(m.id, m.vendorFiles)) continue;
        std::string error;
        if (!catalog.loadRuntime(m, &error) && !error.empty()) logWarn("{}", error);
    }
}

bool vendorFilesInstalled(const std::string& packageId, const VendorFiles& files) {
    return !findVendorFiles(packageId, files.version, files.fileNames()).empty();
}

std::string VendorInstall::install(const VendorFiles& files, const fs::path& folder, std::atomic<uint64_t>* doneBytes, fs::path* current, std::mutex* mutex) {
    fs::path work = folder;
    work += ".part";
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work / "files", ec);
    if (ec) return ec.message();
    std::string out;
    uint64_t done = 0;
    int number = 0;
    const auto failed = [&](const std::string& why) {
        fs::remove_all(work, ec);
        return why;
    };
    for (const VendorDownload& d : files.downloads) {
        const fs::path file = work / ("download" + std::to_string(number++) + (d.archive ? ".zip" : ""));
        if (current && mutex) {
            std::lock_guard lock(*mutex);
            *current = file;
        }
        if (GitClient::exec("curl -fsSL --max-time 3600 -o " + GitClient::quote(pathToUtf8(file)) + " " + GitClient::quote(d.url), out) != 0)
            return failed("curl: " + out.substr(0, 300));
        const std::string actual = sha256File(file);
        if (actual != d.sha256) return failed(trf("{} is not the file this package was made for (SHA-256 {}, expected {}): not installed.", d.url, actual, d.sha256));
        if (current && mutex) {
            std::lock_guard lock(*mutex);
            current->clear();
        }
        done += d.size;
        if (doneBytes) *doneBytes = done;
        fs::path from = file;
        if (d.archive) {
            // only the files named in package.json come out of the archive
            const fs::path unpacked = work / ("unpacked" + std::to_string(number));
            fs::create_directories(unpacked, ec);
#ifdef __linux__
            std::string command = "unzip -q -o " + GitClient::quote(pathToUtf8(file));  // (GNU tar reads no .zip)
#else
            std::string command = tarCommand() + " -xf " + GitClient::quote(pathToUtf8(file)) + " -C " + GitClient::quote(pathToUtf8(unpacked));
#endif
            for (const auto& [path, name] : d.files) command += " " + GitClient::quote(path);
#ifdef __linux__
            command += " -d " + GitClient::quote(pathToUtf8(unpacked));
#endif
            if (GitClient::exec(command, out) != 0) return failed(trf("Cannot unpack {}: {}", d.url, out.substr(0, 300)));
            from = unpacked;
        }
        for (const auto& [path, name] : d.files) {
            const fs::path source = d.archive ? from / pathFromUtf8(path) : from;
            if (!fs::is_regular_file(fs::symlink_status(source, ec))) return failed(trf("{} has no file {}.", d.url, path));
            fs::rename(source, work / "files" / pathFromUtf8(name), ec);
            if (ec) return failed(ec.message());
        }
        if (d.archive) fs::remove(file, ec);
    }
    fs::remove_all(folder, ec);
    if (!ec) fs::rename(work / "files", folder, ec);
    if (ec) return failed(trf("Cannot write {}: {} (a running game or editor may use the files: close it and try again).", pathToUtf8(folder), ec.message()));
    fs::remove_all(work, ec);
    return {};
}

bool VendorInstall::start(const std::string& packageId, const VendorFiles& files) {
    if (state_ != 0) return false;
    wait();
    id_ = packageId;
    doneBytes_ = 0;
    totalBytes_ = files.downloadSize();
    current_.clear();
    state_ = 1;
    logInfo("{}", trf("Downloading {} {}...", files.name, files.version));
    thread_ = std::thread([this, files] {
        const fs::path folder = vendorInstallFolder(id_, files.version);
        const std::string error = folder.empty() ? std::string(tr("no folder for the user's files")) : install(files, folder, &doneBytes_, &current_, &mutex_);
        ok_ = error.empty();
        status_ = ok_ ? trf("{} {} is installed.", files.name, files.version) : trf("{} was not installed: {}", files.name, error);
        state_ = 2;
    });
    return true;
}

float VendorInstall::progress() const {
    if (totalBytes_ == 0) return 0.0f;
    uint64_t bytes = doneBytes_;
    std::error_code ec;
    {
        std::lock_guard lock(mutex_);
        if (!current_.empty())
            if (const auto size = fs::file_size(current_, ec); !ec) bytes += size;
    }
    return std::clamp(static_cast<float>(static_cast<double>(bytes) / static_cast<double>(totalBytes_)), 0.0f, 1.0f);
}

bool VendorInstall::finished(bool& ok, std::string& status) {
    if (state_ != 2) return false;
    wait();
    state_ = 0;
    ok = ok_;
    status = status_;
    return true;
}

void VendorInstall::wait() {
    if (thread_.joinable()) thread_.join();
}

}  // namespace me::editor

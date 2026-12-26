#include "me/core/VirtualFiles.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include "me/assets/RuntimeMeshes.h"
#include "me/core/ContentPackage.h"
#include "me/core/Log.h"

namespace me::vfs {
namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// The key of an absolute path, comparable with a mount's root.
std::string absoluteKey(const fs::path& path) {
    std::error_code ec;
    fs::path p = path.is_absolute() ? path : fs::absolute(path, ec);
    const std::string s = utf8(p.lexically_normal());
    // ContentPackage::key() drops a leading '/': kept, so that "/a" (POSIX root) and "a" stay different
    return (!s.empty() && s[0] == '/' ? "/" : "") + ContentPackage::key(s);
}

struct Child {
    std::string name;  // as written in the package
    bool directory = false;
    const PackedFile* file = nullptr;
};

struct Mount {
    std::unique_ptr<ContentPackage> package;
    std::string root;      // absoluteKey of the mount folder
    std::string rootPath;  // the same as written (upper / lower case kept), when it has the same length
    std::string alias;     // absoluteKey of the folder as given, when links or short names (RUNNER~1) resolved differently
    std::unordered_map<std::string, std::vector<Child>> dirs;  // folder key relative to root ("" = root) -> children

    // The key relative to root; false when `key` is not under it.
    bool relative(const std::string& key, std::string& rel) const {
        if (key.size() < root.size() || key.compare(0, root.size(), root) != 0) return false;
        if (key.size() == root.size()) {
            rel.clear();
            return true;
        }
        if (!root.empty() && key[root.size()] != '/') return false;
        rel = key.substr(root.empty() ? 0 : root.size() + 1);
        return true;
    }
};

std::shared_mutex g_mutex;
std::vector<std::unique_ptr<Mount>> g_mounts;  // mount order; lookups go from the back
std::mutex g_missingMutex;
std::function<void(const fs::path&)> g_missing;  // setMissingHandler()

std::map<std::string, std::vector<std::string>> g_expected;  // expect(): folder key -> file names (under g_mutex)
std::atomic<uint32_t> g_generation{0};

// The key of a path asked for: a path through a mount's folder as given (not resolved) is moved to its resolved root.
std::string lookupKey(const fs::path& path) {
    std::string key = absoluteKey(path);
    for (const auto& m : g_mounts) {
        const std::string& a = m->alias;
        if (a.empty() || key.size() < a.size() || key.compare(0, a.size(), a) != 0) continue;
        if (key.size() > a.size() && key[a.size()] != '/') continue;
        return m->root + key.substr(a.size());
    }
    return key;
}

class PackedFileHandle final : public File {
public:
    PackedFileHandle(const uint8_t* bytes, uint64_t size) : bytes_(bytes), size_(size) {}
    PackedFileHandle(std::vector<uint8_t> owned) : owned_(std::move(owned)), bytes_(owned_.data()), size_(owned_.size()) {}
    uint64_t size() const override { return size_; }
    size_t read(uint64_t offset, void* dst, size_t count) override {
        if (offset >= size_) return 0;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(count, size_ - offset));
        std::memcpy(dst, bytes_ + offset, n);
        return n;
    }
    const uint8_t* data() const override { return bytes_; }

private:
    std::vector<uint8_t> owned_;
    const uint8_t* bytes_;
    uint64_t size_;
};

// A compressed file in parts: reading some of it unpacks the parts it touches.
class PartsFileHandle final : public File {
public:
    PartsFileHandle(const ContentPackage& package, const PackedFile& file) : package_(package), file_(file) {}
    uint64_t size() const override { return file_.size; }
    size_t read(uint64_t offset, void* dst, size_t count) override {
        if (offset >= file_.size) return 0;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(count, file_.size - offset));
        std::string error;
        if (package_.readPart(file_, offset, dst, n, kept_, &error)) return n;
        logError("{}", error);
        return 0;
    }

private:
    const ContentPackage& package_;
    const PackedFile& file_;
    ContentPackage::KeptPart kept_;
};

class DiskFile final : public File {
public:
    DiskFile(std::ifstream in, uint64_t size) : in_(std::move(in)), size_(size) {}
    uint64_t size() const override { return size_; }
    size_t read(uint64_t offset, void* dst, size_t count) override {
        if (offset >= size_) return 0;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(count, size_ - offset));
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(offset));
        in_.read(static_cast<char*>(dst), static_cast<std::streamsize>(n));
        return static_cast<size_t>(in_.gcount());
    }

private:
    std::ifstream in_;
    uint64_t size_;
};

// What a path is in the packages (the last mount that has it). Call with g_mutex held.
struct Found {
    const Mount* mount = nullptr;
    const PackedFile* file = nullptr;  // null: a folder
    bool covered = false;              // the path is under a mount's folder (found or not)
};

Found findPacked(const fs::path& path) {
    Found found;
    if (g_mounts.empty()) return found;
    const std::string key = lookupKey(path);
    std::string rel;
    for (auto it = g_mounts.rbegin(); it != g_mounts.rend(); ++it) {
        const Mount& m = **it;
        if (!m.relative(key, rel)) continue;
        found.covered = true;
        if (const PackedFile* f = m.package->find(rel)) {
            found.mount = &m;
            found.file = f;
            return found;
        }
        if (m.dirs.count(rel)) {
            found.mount = &m;
            return found;
        }
    }
    // a folder on the way to a mount's folder (<game>/Content when only Content/Audio is packed)
    for (auto it = g_mounts.rbegin(); it != g_mounts.rend(); ++it)
        if ((*it)->root.size() > key.size() + 1 && (*it)->root.compare(0, key.size(), key) == 0 && (*it)->root[key.size()] == '/') {
            found.mount = it->get();
            return found;
        }
    return found;
}

bool fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

std::unique_ptr<File> failOpen(std::string* error, std::string why) {
    fail(error, std::move(why));
    return nullptr;
}

template <class Bytes>
bool readImpl(const fs::path& path, Bytes& out, std::string* error) {
    if (RuntimeMeshes::isFile(path)) {
        const RuntimeMeshBytes bytes = RuntimeMeshes::instance().find(path);
        if (!bytes) return fail(error, "no runtime mesh " + utf8(path.filename()));
        out.assign(bytes->begin(), bytes->end());
        return true;
    }
    {
        std::shared_lock lock(g_mutex);
        const Found f = findPacked(path);
        if (f.file) return f.mount->package->read(*f.file, out, error);
        if (f.mount) return fail(error, utf8(path) + " is a folder");
    }
    std::error_code ec;
    if (fs::is_directory(path, ec)) return fail(error, utf8(path) + " is a folder");  // opens on Linux, with a nonsense size
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        reportMissing(path);
        return fail(error, "cannot open " + utf8(path));
    }
    const std::streamoff size = in.tellg();
    if (size < 0) return fail(error, "cannot read " + utf8(path));
    out.resize(static_cast<size_t>(size));
    in.seekg(0);
    if (size > 0 && !in.read(reinterpret_cast<char*>(out.data()), size)) return fail(error, "cannot read " + utf8(path));
    return true;
}

}  // namespace

bool mount(const fs::path& package, const fs::path& folder, std::string* error) {
    auto pkg = ContentPackage::open(package, error);
    return pkg && mount(std::move(pkg), folder);
}

void setMissingHandler(std::function<void(const fs::path&)> handler) {
    std::lock_guard lock(g_missingMutex);
    g_missing = std::move(handler);
}

void reportMissing(const fs::path& path) {
    std::function<void(const fs::path&)> handler;
    {
        std::lock_guard lock(g_missingMutex);
        handler = g_missing;
    }
    if (handler) handler(path);
}

void expect(const std::vector<fs::path>& files) {
    std::unique_lock lock(g_mutex);
    g_expected.clear();
    for (const fs::path& file : files) g_expected[lookupKey(file.parent_path())].push_back(utf8(file.filename()));
}

uint32_t generation() { return g_generation.load(std::memory_order_acquire); }

bool mount(std::unique_ptr<ContentPackage> pkg, const fs::path& folder) {
    if (!pkg) return false;
    const fs::path package = pkg->file();
    auto m = std::make_unique<Mount>();
    fs::path at = folder;
    if (at.empty()) {
        std::error_code ec;
        at = fs::absolute(package, ec).parent_path();
        if (!pkg->mountFolder().empty()) at /= fs::path(std::u8string(reinterpret_cast<const char8_t*>(pkg->mountFolder().data()), pkg->mountFolder().size()));
    }
    const std::string given = absoluteKey(at);
    {
        std::error_code ec;  // the folder need not exist; links on the way resolved like AssetDatabase does
        const fs::path canonical = fs::weakly_canonical(at, ec);
        if (!ec) at = canonical;
    }
    m->root = absoluteKey(at);
    if (given != m->root) m->alias = given;
    m->rootPath = utf8(at.lexically_normal());
    while (!m->rootPath.empty() && m->rootPath.back() == '/') m->rootPath.pop_back();
    m->dirs[""];
    for (const PackedFile& f : pkg->files()) {
        // every folder on the way: "a/b/c.txt" -> "" has "a", "a" has "b", "a/b" has "c.txt"
        std::string dirKey;
        size_t start = 0;
        const std::string& p = f.path;
        for (;;) {
            const size_t slash = p.find('/', start);
            const std::string name = p.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            auto& children = m->dirs[dirKey];
            if (slash == std::string::npos) {
                children.push_back({name, false, &f});
                break;
            }
            const std::string childKey = ContentPackage::key(dirKey.empty() ? name : dirKey + "/" + name);
            if (!m->dirs.count(childKey)) {
                children.push_back({name, true, nullptr});
                m->dirs[childKey];
            }
            dirKey = childKey;
            start = slash + 1;
        }
    }
    logInfo("content: {} ({} files) at {}", utf8(package.filename()), pkg->files().size(), utf8(at));
    m->package = std::move(pkg);
    std::unique_lock lock(g_mutex);
    g_mounts.push_back(std::move(m));
    g_generation.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

int mountAll(const fs::path& dir, std::string* error) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec))
        if (entry.is_regular_file(ec) && entry.path().extension() == kContentPackageExtension) files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files)
        if (!mount(f, {}, error)) return -1;
    return static_cast<int>(files.size());
}

void unmountAll() {
    std::unique_lock lock(g_mutex);
    g_expected.clear();
    g_mounts.clear();
}

std::vector<const ContentPackage*> mounted() {
    std::shared_lock lock(g_mutex);
    std::vector<const ContentPackage*> out;
    for (const auto& m : g_mounts) out.push_back(m->package.get());
    return out;
}

bool isPacked(const fs::path& path) {
    std::shared_lock lock(g_mutex);
    return findPacked(path).covered;
}

bool exists(const fs::path& path) {
    if (RuntimeMeshes::isFile(path)) return RuntimeMeshes::instance().find(path) != nullptr;
    {
        std::shared_lock lock(g_mutex);
        if (findPacked(path).mount) return true;
    }
    std::error_code ec;
    return fs::exists(path, ec);
}

bool isFile(const fs::path& path) {
    if (RuntimeMeshes::isFile(path)) return RuntimeMeshes::instance().find(path) != nullptr;
    {
        std::shared_lock lock(g_mutex);
        const Found f = findPacked(path);
        if (f.mount) return f.file != nullptr;
    }
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

bool isDirectory(const fs::path& path) {
    {
        std::shared_lock lock(g_mutex);
        const Found f = findPacked(path);
        if (f.mount) return f.file == nullptr;
    }
    std::error_code ec;
    return fs::is_directory(path, ec);
}

bool fileSize(const fs::path& path, uint64_t& size) {
    if (RuntimeMeshes::isFile(path)) {
        const RuntimeMeshBytes bytes = RuntimeMeshes::instance().find(path);
        if (bytes) size = bytes->size();
        return bytes != nullptr;
    }
    {
        std::shared_lock lock(g_mutex);
        const Found f = findPacked(path);
        if (f.file) {
            size = f.file->size;
            return true;
        }
        if (f.mount) return false;
    }
    std::error_code ec;
    const auto s = fs::file_size(path, ec);
    if (ec) return false;
    size = static_cast<uint64_t>(s);
    return true;
}

bool read(const fs::path& path, std::string& out, std::string* error) { return readImpl(path, out, error); }
bool read(const fs::path& path, std::vector<uint8_t>& out, std::string* error) { return readImpl(path, out, error); }

std::unique_ptr<File> open(const fs::path& path, std::string* error) {
    if (RuntimeMeshes::isFile(path)) {
        std::vector<uint8_t> bytes;
        if (!readImpl(path, bytes, error)) return nullptr;
        return std::make_unique<PackedFileHandle>(std::move(bytes));
    }
    {
        std::shared_lock lock(g_mutex);
        const Found f = findPacked(path);
        if (f.file) {
            if (const uint8_t* bytes = f.mount->package->storedBytes(*f.file)) return std::make_unique<PackedFileHandle>(bytes, f.file->size);
            if (f.mount->package->inParts(*f.file)) return std::make_unique<PartsFileHandle>(*f.mount->package, *f.file);
            std::vector<uint8_t> owned;
            if (!f.mount->package->read(*f.file, owned, error)) return nullptr;
            return std::make_unique<PackedFileHandle>(std::move(owned));
        }
        if (f.mount) return failOpen(error, utf8(path) + " is a folder");
    }
    std::error_code ec;
    if (fs::is_directory(path, ec)) return failOpen(error, utf8(path) + " is a folder");
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) {
        reportMissing(path);
        return failOpen(error, "cannot open " + utf8(path));
    }
    const std::streamoff size = in.tellg();
    if (size < 0) return failOpen(error, "cannot read " + utf8(path));
    return std::make_unique<DiskFile>(std::move(in), static_cast<uint64_t>(size));
}

std::vector<Entry> list(const fs::path& folder) {
    std::map<std::string, Entry> byKey;  // key of the name -> entry
    {
        std::shared_lock lock(g_mutex);
        if (!g_mounts.empty()) {
            const std::string key = lookupKey(folder);
            std::string rel;
            for (const auto& m : g_mounts) {  // later mounts replace earlier entries of the same name
                // a mount below this folder shows as a folder ("Audio" in Content/ for Content/Audio)
                if (m->root.size() > key.size() + 1 && m->root.compare(0, key.size(), key) == 0 && m->root[key.size()] == '/') {
                    const size_t start = key.size() + 1, slash = m->root.find('/', start);
                    const size_t length = slash == std::string::npos ? std::string::npos : slash - start;
                    const std::string& spelled = m->rootPath.size() == m->root.size() ? m->rootPath : m->root;
                    byKey[m->root.substr(start, length)] = Entry{spelled.substr(start, length), true, 0};
                    continue;
                }
                if (!m->relative(key, rel)) continue;
                auto it = m->dirs.find(rel);
                if (it == m->dirs.end()) continue;
                for (const Child& c : it->second) byKey[ContentPackage::key(c.name)] = Entry{c.name, c.directory, c.file ? c.file->size : 0};
            }
        }
        if (!g_expected.empty())
            if (const auto it = g_expected.find(lookupKey(folder)); it != g_expected.end())
                for (const std::string& name : it->second) byKey.try_emplace(ContentPackage::key(name), Entry{name, false, 0});
    }
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        const std::string name = utf8(e.path().filename());
        const std::string k = ContentPackage::key(name);
        if (byKey.count(k)) continue;
        Entry entry{name, e.is_directory(ec), 0};
        if (!entry.directory) {
            const auto s = e.file_size(ec);
            entry.size = ec ? 0 : static_cast<uint64_t>(s);
        }
        byKey.emplace(k, std::move(entry));
    }
    std::vector<Entry> out;
    out.reserve(byKey.size());
    for (auto& [k, e] : byKey) out.push_back(std::move(e));
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
    return out;
}

std::vector<std::string> listFiles(const fs::path& folder) {
    std::vector<std::string> out;
    std::vector<std::pair<fs::path, std::string>> stack{{folder, std::string()}};
    while (!stack.empty()) {
        auto [dir, prefix] = std::move(stack.back());
        stack.pop_back();
        for (const Entry& e : list(dir)) {
            std::string rel = prefix.empty() ? e.name : prefix + "/" + e.name;
            if (e.directory) stack.emplace_back(dir / fs::path(std::u8string(reinterpret_cast<const char8_t*>(e.name.data()), e.name.size())), rel);
            else out.push_back(std::move(rel));
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace me::vfs

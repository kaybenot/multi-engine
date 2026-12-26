#include "me/core/ContentPackage.h"
#include "me/core/JobSystem.h"  // kThreads

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>

#include <zstd.h>
#include <xxhash.h>  // zstd's copy (ZSTD_XXH64)

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace me {
namespace fs = std::filesystem;

namespace {

// The header, 64 bytes. Written field by field (no struct padding in the file).
constexpr size_t kHeaderSize = 64;
constexpr size_t kRecordSize = 8 * 4 + 4 + 2 + 1 + 1;  // offset, packedSize, size, hash, pathOffset, pathLength, method, reserved
constexpr uint64_t kAlign = 16, kStoredAlign = 4096;
constexpr size_t kMaxMountFolder = 16;  // bytes in the header (zero-padded)

void put(std::string& out, const void* p, size_t n) { out.append(static_cast<const char*>(p), n); }
template <class T>
void put(std::string& out, T v) {
    static_assert(std::is_trivially_copyable_v<T>);
    put(out, &v, sizeof v);  // the engine runs on little-endian machines only (x64, arm64)
}
template <class T>
T get(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

bool fail(std::string* error, std::string why) {
    if (error) *error = std::move(why);
    return false;
}

std::unique_ptr<ContentPackage> failOpen(std::string* error, std::string why) {
    fail(error, std::move(why));
    return nullptr;
}

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

}  // namespace

std::string ContentPackage::key(std::string_view path) {
    std::string k;
    k.reserve(path.size());
    for (char c : path) k += c == '\\' ? '/' : lowerAscii(c);
    // "./a//b/" -> "a/b"
    std::string out;
    out.reserve(k.size());
    size_t i = 0;
    while (i <= k.size()) {
        const size_t j = std::min(k.find('/', i), k.size());
        const std::string_view part(k.data() + i, j - i);
        if (!part.empty() && part != ".") {
            if (!out.empty()) out += '/';
            out += part;
        }
        i = j + 1;
    }
    return out;
}

bool isCompressedFormat(const fs::path& file) {
    std::string ext = file.extension().string();
    for (char& c : ext) c = lowerAscii(c);
    static const char* const kCompressed[] = {".ogg", ".mp3", ".flac", ".opus", ".png", ".jpg", ".jpeg", ".webp", ".ktx2", ".zip", ".mp4", ".webm", ".gz", ".zst",
                                              ".acoustics", ".lightmap", ".lightprobes"};  // (the last three are read in parts while the game runs: what is around the listener, the camera)
    for (const char* e : kCompressed)
        if (ext == e) return true;
    return false;
}

// ---- reading ----------------------------------------------------------------------------------------------------

ContentPackage::~ContentPackage() {
    if (owned_) {
        std::free(const_cast<uint8_t*>(data_));
        return;
    }
#ifdef _WIN32
    if (data_) UnmapViewOfFile(data_);
    if (mapping_) CloseHandle(static_cast<HANDLE>(mapping_));
    if (handle_ && handle_ != INVALID_HANDLE_VALUE) CloseHandle(static_cast<HANDLE>(handle_));
#else
    if (data_) munmap(const_cast<uint8_t*>(data_), static_cast<size_t>(size_));
#endif
}

std::unique_ptr<ContentPackage> ContentPackage::open(const fs::path& file, std::string* error) {
    std::unique_ptr<ContentPackage> p(new ContentPackage());
    p->file_ = file;
    const std::string name = file.filename().string();
#ifdef _WIN32
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return failOpen(error, "cannot open " + name);
    p->handle_ = h;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size)) return failOpen(error, "cannot read " + name);
    p->size_ = static_cast<uint64_t>(size.QuadPart);
    if (p->size_ < kHeaderSize) return failOpen(error, name + " is not a content package (too short)");
    HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m) return failOpen(error, "cannot map " + name);
    p->mapping_ = m;
    p->data_ = static_cast<const uint8_t*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0));
    if (!p->data_) return failOpen(error, "cannot map " + name);
#else
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return failOpen(error, "cannot open " + name);
    struct stat st{};
    if (fstat(fd, &st) != 0) {
        ::close(fd);
        return failOpen(error, "cannot read " + name);
    }
    p->size_ = static_cast<uint64_t>(st.st_size);
    if (p->size_ < kHeaderSize) {
        ::close(fd);
        return failOpen(error, name + " is not a content package (too short)");
    }
    void* map = mmap(nullptr, static_cast<size_t>(p->size_), PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);  // the mapping keeps the file
    if (map == MAP_FAILED) return failOpen(error, "cannot map " + name);
    p->data_ = static_cast<const uint8_t*>(map);
#endif
    if (!p->readTable(error)) return nullptr;
    return p;
}

std::unique_ptr<ContentPackage> ContentPackage::openMemory(void* bytes, size_t size, const fs::path& file, std::string* error) {
    std::unique_ptr<ContentPackage> p(new ContentPackage());
    p->file_ = file;
    p->data_ = static_cast<const uint8_t*>(bytes);
    p->size_ = size;
    p->owned_ = true;
    if (!bytes || size < kHeaderSize) return failOpen(error, file.filename().string() + " is not a content package (too short)");
    if (!p->readTable(error)) return nullptr;
    return p;
}

bool ContentPackage::readTable(std::string* error) {
    const std::string name = file_.filename().string();
    const uint8_t* h0 = data_;
    if (std::memcmp(h0, kContentPackageMagic, 8) != 0) return fail(error, name + " is not a content package");
    const uint32_t version = get<uint32_t>(h0 + 8);
    if (version != kContentPackageVersion)
        return fail(error, name + ": content package version " + std::to_string(version) + ", this engine reads " +
                                   std::to_string(kContentPackageVersion));
    // 12: flags (none yet), 20: reserved
    const uint32_t count = get<uint32_t>(h0 + 16);
    const uint64_t tocOffset = get<uint64_t>(h0 + 24), tocPacked = get<uint64_t>(h0 + 32), tocSize = get<uint64_t>(h0 + 40);
    const char* mount = reinterpret_cast<const char*>(h0 + 48);
    mountFolder_.assign(mount, strnlen(mount, kMaxMountFolder));
    if (tocOffset > size_ || tocPacked > size_ - tocOffset || tocSize < uint64_t(count) * kRecordSize || tocSize > (uint64_t(1) << 32))
        return fail(error, name + " is damaged (table of contents)");
    std::string toc(static_cast<size_t>(tocSize), '\0');
    const size_t got = ZSTD_decompress(toc.data(), toc.size(), data_ + tocOffset, static_cast<size_t>(tocPacked));
    if (ZSTD_isError(got) || got != toc.size()) return fail(error, name + " is damaged (table of contents)");
    const auto* r = reinterpret_cast<const uint8_t*>(toc.data());
    const size_t paths = size_t(count) * kRecordSize;
    files_.resize(count);
    for (uint32_t i = 0; i < count; ++i, r += kRecordSize) {
        PackedFile& f = files_[i];
        f.offset = get<uint64_t>(r);
        f.packedSize = get<uint64_t>(r + 8);
        f.size = get<uint64_t>(r + 16);
        f.hash = get<uint64_t>(r + 24);
        const uint32_t pathOffset = get<uint32_t>(r + 32);
        const uint16_t pathLength = get<uint16_t>(r + 36);
        f.method = static_cast<PackedMethod>(r[38]);
        if (paths + pathOffset + pathLength > toc.size() || f.offset > size_ || f.packedSize > size_ - f.offset ||
            (f.method != PackedMethod::Stored && f.method != PackedMethod::Zstd) || (f.method == PackedMethod::Stored && f.packedSize != f.size))
            return fail(error, name + " is damaged (file " + std::to_string(i) + ")");
        f.path.assign(toc.data() + paths + pathOffset, pathLength);
    }
    // sorted by key when written; sort again in case a writer did not
    std::sort(files_.begin(), files_.end(), [](const PackedFile& a, const PackedFile& b) { return key(a.path) < key(b.path); });
    keys_.reserve(count);
    for (const PackedFile& f : files_) keys_.push_back(key(f.path));
    return true;
}

const PackedFile* ContentPackage::find(std::string_view path) const {
    const std::string k = key(path);
    auto it = std::lower_bound(keys_.begin(), keys_.end(), k);
    return it != keys_.end() && *it == k ? &files_[static_cast<size_t>(it - keys_.begin())] : nullptr;
}

const uint8_t* ContentPackage::storedBytes(const PackedFile& f) const { return f.method == PackedMethod::Stored ? data_ + f.offset : nullptr; }

bool ContentPackage::readInto(const PackedFile& f, uint8_t* dst, std::string* error) const {
    if (f.method == PackedMethod::Stored) {
        if (f.size) std::memcpy(dst, data_ + f.offset, static_cast<size_t>(f.size));
        return true;
    }
    const size_t got = ZSTD_decompress(dst, static_cast<size_t>(f.size), data_ + f.offset, static_cast<size_t>(f.packedSize));
    if (ZSTD_isError(got) || got != f.size) return fail(error, file_.filename().string() + ": " + f.path + " is damaged");
    return true;
}

bool ContentPackage::read(const PackedFile& f, std::string& out, std::string* error) const {
    out.resize(static_cast<size_t>(f.size));
    return readInto(f, reinterpret_cast<uint8_t*>(out.data()), error);
}

bool ContentPackage::read(const PackedFile& f, std::vector<uint8_t>& out, std::string* error) const {
    out.resize(static_cast<size_t>(f.size));
    return readInto(f, out.data(), error);
}

// Files in parts start with a skippable frame: magic, size of what follows, then kPartsTag, bytes of a part when unpacked,
// how many parts, and how many bytes each one's frame has.
namespace {
constexpr uint32_t kSkippableMagic = 0x184D2A5D;
constexpr uint32_t kPartsTag = 0x5452504D;  // "MPRT"

struct Parts {
    uint32_t bytes = 0, count = 0;
    const uint8_t* sizes = nullptr;   // u32 each
    const uint8_t* frames = nullptr;  // one after another
};

uint32_t readU32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

bool findParts(const uint8_t* data, uint64_t packedSize, uint64_t size, Parts& out) {
    if (packedSize < 20 || readU32(data) != kSkippableMagic || readU32(data + 8) != kPartsTag) return false;
    out.bytes = readU32(data + 12);
    out.count = readU32(data + 16);
    if (out.bytes == 0 || out.count != (size + out.bytes - 1) / out.bytes || readU32(data + 4) != 12 + uint64_t{out.count} * 4 ||
        packedSize < 20 + uint64_t{out.count} * 4)
        return false;
    out.sizes = data + 20;
    out.frames = data + 20 + uint64_t{out.count} * 4;
    return true;
}

// The file's bytes in parts ("" when a part cannot be packed).
std::string packParts(ZSTD_CCtx* cctx, const std::string& data) {
    const size_t part = ContentPackage::kPartBytes, count = (data.size() + part - 1) / part;
    std::string out(20 + count * 4, '\0');
    auto put = [&](size_t at, uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    put(0, kSkippableMagic);
    put(4, static_cast<uint32_t>(12 + count * 4));
    put(8, kPartsTag);
    put(12, static_cast<uint32_t>(part));
    put(16, static_cast<uint32_t>(count));
    std::string frame(ZSTD_compressBound(part), '\0');
    for (size_t i = 0; i < count; ++i) {
        const size_t from = i * part;
        const size_t got = ZSTD_compress2(cctx, frame.data(), frame.size(), data.data() + from, std::min(part, data.size() - from));
        if (ZSTD_isError(got)) return {};
        put(20 + i * 4, static_cast<uint32_t>(got));
        out.append(frame.data(), got);
    }
    return out;
}

bool wantsParts(const std::string& path, size_t size) {
    return size > ContentPackage::kPartBytes && path.size() > 4 && ContentPackage::key(path).ends_with(".tex");
}
}  // namespace

bool ContentPackage::inParts(const PackedFile& f) const {
    Parts parts;
    return f.method == PackedMethod::Zstd && findParts(data_ + f.offset, f.packedSize, f.size, parts);
}

bool ContentPackage::readPart(const PackedFile& f, uint64_t offset, void* dst, size_t count, KeptPart& kept, std::string* error) const {
    if (offset > f.size || count > f.size - offset) return fail(error, file_.filename().string() + ": " + f.path + " ends before what is read");
    if (count == 0) return true;
    auto* out = static_cast<uint8_t*>(dst);
    if (const uint8_t* stored = storedBytes(f)) {
        std::memcpy(out, stored + offset, count);
        return true;
    }
    Parts parts;
    if (!findParts(data_ + f.offset, f.packedSize, f.size, parts)) {
        std::vector<uint8_t> whole;
        if (!read(f, whole, error)) return false;
        std::memcpy(out, whole.data() + offset, count);
        return true;
    }
    const uint8_t* end = data_ + f.offset + f.packedSize;
    const uint8_t* frame = parts.frames;
    const size_t first = static_cast<size_t>(offset / parts.bytes), last = static_cast<size_t>((offset + count - 1) / parts.bytes);
    for (size_t i = 0; i <= last; ++i) {
        const uint32_t packed = readU32(parts.sizes + i * 4);
        if (packed > static_cast<size_t>(end - frame)) return fail(error, file_.filename().string() + ": " + f.path + " is damaged");
        if (i >= first) {
            const uint64_t start = uint64_t{i} * parts.bytes;
            const size_t size = static_cast<size_t>(std::min<uint64_t>(parts.bytes, f.size - start));
            const uint64_t from = std::max(offset, start), to = std::min(offset + count, start + size);
            const bool held = kept.file == &f && kept.index == i && kept.bytes.size() == size;
            uint8_t* into = out + (from - offset);
            const bool whole = from == start && to == start + size;
            if (!held) {
                if (!whole) {
                    kept.file = nullptr;
                    kept.bytes.resize(size);
                }
                const size_t got = ZSTD_decompress(whole ? into : kept.bytes.data(), size, frame, packed);
                if (ZSTD_isError(got) || got != size) return fail(error, file_.filename().string() + ": " + f.path + " is damaged");
                if (!whole) {
                    kept.file = &f;
                    kept.index = i;
                }
            }
            if (held || !whole) std::memcpy(into, kept.bytes.data() + (from - start), static_cast<size_t>(to - from));
        }
        frame += packed;
    }
    return true;
}

bool ContentPackage::verify(std::string* error) const {
    std::vector<uint8_t> bytes;
    for (const PackedFile& f : files_) {
        if (!read(f, bytes, error)) return false;
        if (ZSTD_XXH64(bytes.data(), bytes.size(), 0) != f.hash) return fail(error, file_.filename().string() + ": " + f.path + " is damaged (hash)");
    }
    return true;
}

// ---- writing ----------------------------------------------------------------------------------------------------

bool writeContentPackage(const ContentPackageInput& in, const fs::path& out, ContentPackageStats* stats, std::string* error,
                         const std::function<void(size_t, size_t)>& progress) {
    if (in.mountFolder.size() > kMaxMountFolder) return fail(error, "mount folder name too long: " + in.mountFolder);
    // every path once (the key decides: a package is read without regard to case)
    std::vector<size_t> order(in.files.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::vector<std::string> keys(in.files.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        keys[i] = ContentPackage::key(in.files[i].path);
        if (keys[i].empty()) return fail(error, "empty path in a content package");
        if (in.files[i].path.size() > 0xFFFF) return fail(error, "path too long: " + in.files[i].path);
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return keys[a] < keys[b]; });
    for (size_t i = 1; i < order.size(); ++i)
        if (keys[order[i]] == keys[order[i - 1]])
            return fail(error, "two files with the same path (upper / lower case does not count): " + in.files[order[i]].path);

    // compress side by side; written in order as they finish (memory: at most a few files ahead)
    struct Result {
        std::string bytes;  // what goes into the package
        PackedFile file;
        std::string error;
        bool done = false;
    };
    const size_t n = order.size();
    std::vector<Result> results(n);
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    std::mutex mutex;
    std::condition_variable cv;
    size_t written = 0;  // results [0, written) are in the file and freed
    // results waiting to be written at most (memory); without threads (the web build) everything is packed first
    const size_t window = kThreads ? 64 : std::max<size_t>(n, 1);
    auto work = [&] {
        ZSTD_CCtx* cctx = ZSTD_createCCtx();
        ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, std::clamp(in.level, 1, ZSTD_maxCLevel()));
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= n || failed) break;
            {
                std::unique_lock lock(mutex);
                cv.wait(lock, [&] { return i < written + window || failed; });
                if (failed) break;
            }
            const ContentPackageInput::File& src = in.files[order[i]];
            Result r;
            r.file.path = src.path;
            std::replace(r.file.path.begin(), r.file.path.end(), '\\', '/');
            std::string data;
            {
                std::ifstream f(src.source, std::ios::binary | std::ios::ate);
                if (!f) {
                    r.error = "cannot read " + src.source.string();
                } else {
                    const auto size = static_cast<std::streamoff>(f.tellg());
                    data.resize(static_cast<size_t>(size));
                    f.seekg(0);
                    if (size > 0 && !f.read(data.data(), size)) r.error = "cannot read " + src.source.string();
                }
            }
            if (r.error.empty()) {
                r.file.size = data.size();
                r.file.hash = ZSTD_XXH64(data.data(), data.size(), 0);
                r.file.method = PackedMethod::Stored;
                if (src.compress && data.size() >= 64 && !isCompressedFormat(src.source)) {
                    const bool parts = wantsParts(src.path, data.size());
                    std::string packed = parts ? packParts(cctx, data) : std::string(ZSTD_compressBound(data.size()), '\0');
                    const size_t got = parts ? packed.size() : ZSTD_compress2(cctx, packed.data(), packed.size(), data.data(), data.size());
                    if (got > 0 && !ZSTD_isError(got) && got < data.size() - data.size() / 32) {  // saves at least ~3%
                        packed.resize(got);
                        r.bytes = std::move(packed);
                        r.file.method = PackedMethod::Zstd;
                    }
                }
                if (r.file.method == PackedMethod::Stored) r.bytes = std::move(data);
                r.file.packedSize = r.bytes.size();
            }
            {
                std::lock_guard lock(mutex);
                if (!r.error.empty()) failed = true;
                r.done = true;
                results[i] = std::move(r);
            }
            cv.notify_all();
        }
        ZSTD_freeCCtx(cctx);
    };

    fs::path temp = out;
    temp += ".tmp";
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file) return fail(error, "cannot write " + temp.string());
    const std::string zeros(kStoredAlign, '\0');
    file.write(zeros.data(), static_cast<std::streamsize>(kHeaderSize));  // the header comes last
    uint64_t pos = kHeaderSize;
    std::vector<PackedFile> table;
    table.reserve(n);
    ContentPackageStats s;

    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const size_t threads = std::min<size_t>(in.threads > 0 ? static_cast<size_t>(in.threads) : hw, std::max<size_t>(n, 1));
    std::vector<std::thread> pool;
    if constexpr (kThreads) {
        for (size_t t = 0; t < threads; ++t) pool.emplace_back(work);
    } else {
        work();
    }
    std::string writeError;
    for (size_t i = 0; i < n; ++i) {
        Result r;
        {
            std::unique_lock lock(mutex);
            cv.wait(lock, [&] { return results[i].done || failed; });
            if (!results[i].done || !results[i].error.empty()) {
                for (size_t j = 0; j < n && writeError.empty(); ++j)
                    if (results[j].done && !results[j].error.empty()) writeError = results[j].error;
                failed = true;
                break;
            }
            r = std::move(results[i]);
            results[i] = Result{};
        }
        const uint64_t align = r.file.method == PackedMethod::Stored && r.file.size >= kStoredAlign ? kStoredAlign : kAlign;
        const uint64_t pad = (align - pos % align) % align;
        file.write(zeros.data(), static_cast<std::streamsize>(pad));
        pos += pad;
        r.file.offset = pos;
        file.write(r.bytes.data(), static_cast<std::streamsize>(r.bytes.size()));
        pos += r.bytes.size();
        if (!file) {
            writeError = "cannot write " + temp.string();
            std::lock_guard lock(mutex);
            failed = true;
            break;
        }
        ++s.files;
        s.compressed += r.file.method == PackedMethod::Zstd ? 1 : 0;
        s.bytes += r.file.size;
        table.push_back(std::move(r.file));
        {
            std::lock_guard lock(mutex);
            written = i + 1;
        }
        cv.notify_all();
        if (progress) progress(i + 1, n);
    }
    cv.notify_all();
    for (std::thread& t : pool) t.join();
    if (failed || table.size() != n) {
        file.close();
        fs::remove(temp, ec);
        return fail(error, writeError.empty() ? "writing " + out.filename().string() + " failed" : writeError);
    }

    // table of contents: records, then the paths
    std::string toc, paths;
    for (const PackedFile& f : table) {
        put(toc, f.offset);
        put(toc, f.packedSize);
        put(toc, f.size);
        put(toc, f.hash);
        put(toc, static_cast<uint32_t>(paths.size()));
        put(toc, static_cast<uint16_t>(f.path.size()));
        put(toc, static_cast<uint8_t>(f.method));
        put(toc, static_cast<uint8_t>(0));
        paths += f.path;
    }
    toc += paths;
    std::string packedToc(ZSTD_compressBound(toc.size()), '\0');
    const size_t tocPacked = ZSTD_compress(packedToc.data(), packedToc.size(), toc.data(), toc.size(), 19);
    if (ZSTD_isError(tocPacked)) {
        file.close();
        fs::remove(temp, ec);
        return fail(error, "compressing the table of contents failed");
    }
    const uint64_t tocOffset = pos;
    file.write(packedToc.data(), static_cast<std::streamsize>(tocPacked));
    pos += tocPacked;

    std::string header;
    put(header, kContentPackageMagic, 8);
    put(header, kContentPackageVersion);
    put(header, uint32_t(0));  // flags
    put(header, static_cast<uint32_t>(n));
    put(header, uint32_t(0));  // reserved
    put(header, tocOffset);
    put(header, static_cast<uint64_t>(tocPacked));
    put(header, static_cast<uint64_t>(toc.size()));
    std::string mount = in.mountFolder;
    std::replace(mount.begin(), mount.end(), '\\', '/');
    mount.resize(kMaxMountFolder, '\0');
    header += mount;  // 48..63
    if (header.size() != kHeaderSize) return fail(error, "content package header");
    file.seekp(0);
    file.write(header.data(), static_cast<std::streamsize>(header.size()));
    file.close();
    if (!file) {
        fs::remove(temp, ec);
        return fail(error, "cannot write " + temp.string());
    }
    fs::rename(temp, out, ec);
    if (ec) {
        fs::remove(out, ec);
        fs::rename(temp, out, ec);
        if (ec) return fail(error, "cannot write " + out.string() + ": " + ec.message());
    }
    s.packedBytes = pos;
    if (stats) *stats = s;
    return true;
}

}  // namespace me

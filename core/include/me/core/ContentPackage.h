#pragma once
// Content packages (.mepak): many files of a game build in one file, compressed with zstd, read through the
// virtual file system (me/core/VirtualFiles.h). Design: docs/design/content-packages.md.
//
// Layout (little endian):
//
//   header (64 bytes)    "MEPAK\r\n\x1a", format version (u32), flags (u32), file count (u32), reserved (u32), table of
//                        contents offset, packed size and size (u64 each), mount folder (16 bytes, zero-padded)
//   file data            every file once, at a 16-byte boundary (4096 for files stored as they are, so they can
//                        be read where they are and handed to a decoder that streams them, e.g. music)
//   table of contents    zstd-compressed: one record per file (path, offset, sizes, method, XXH64 of the content)
//                        followed by the paths (UTF-8, '/' separators, relative to the mount folder)
//
// A file is stored as it is when compression does not pay (already compressed formats such as .ogg or .ktx2, or
// less than ~3% saved); everything else is one zstd frame. Textures (.tex) bigger than kPartBytes are several frames of
// that many bytes, so that a level of detail can be read without unpacking the others (docs/design/texture-streaming.md);
// a skippable frame before them says how long each one is. Any zstd reader still unpacks them as one file. The mount folder ("Content", "shaders") is relative to
// the folder the package is in: a game's Content.mepak next to its executable appears as <game>/Content/....
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace me {

inline constexpr char kContentPackageMagic[8] = {'M', 'E', 'P', 'A', 'K', '\r', '\n', '\x1a'};
inline constexpr uint32_t kContentPackageVersion = 1;
inline constexpr const char* kContentPackageExtension = ".mepak";

enum class PackedMethod : uint8_t {
    Stored = 0,  // the bytes as they are
    Zstd = 1,    // zstd: one frame, or several in parts (ContentPackage::inParts)
};

struct PackedFile {
    std::string path;          // relative to the mount folder, '/' separators, as written
    uint64_t offset = 0;       // in the package
    uint64_t packedSize = 0;   // bytes in the package
    uint64_t size = 0;         // bytes of the file
    uint64_t hash = 0;         // XXH64 of the file's bytes (seed 0)
    PackedMethod method = PackedMethod::Stored;
};

// A package opened for reading: memory-mapped, the table of contents in memory. Safe to read from many threads.
class ContentPackage {
public:
    ~ContentPackage();
    ContentPackage(const ContentPackage&) = delete;
    ContentPackage& operator=(const ContentPackage&) = delete;

    static std::unique_ptr<ContentPackage> open(const std::filesystem::path& file, std::string* error = nullptr);
    // A package whose bytes are in memory already (downloaded by a web game): `file` is only its name, and where its
    // mount folder is relative to. Takes the bytes, which must come from malloc.
    static std::unique_ptr<ContentPackage> openMemory(void* bytes, size_t size, const std::filesystem::path& file, std::string* error = nullptr);

    const std::filesystem::path& file() const { return file_; }
    // The folder the files appear in, relative to the package's folder ("Content"); empty: the package's folder.
    const std::string& mountFolder() const { return mountFolder_; }
    const std::vector<PackedFile>& files() const { return files_; }
    // A file by its path (relative to the mount folder; upper / lower case and '\' do not matter), or null.
    const PackedFile* find(std::string_view path) const;

    // The bytes of a stored file where they are in the mapped package (valid while the package is open), or null
    // for a compressed file.
    const uint8_t* storedBytes(const PackedFile& f) const;
    // The whole file (unpacks a compressed one). False: the package is damaged (error says why).
    bool read(const PackedFile& f, std::string& out, std::string* error = nullptr) const;
    bool read(const PackedFile& f, std::vector<uint8_t>& out, std::string* error = nullptr) const;
    // The file is packed in parts: readPart() unpacks only those it needs.
    bool inParts(const PackedFile& f) const;
    static constexpr uint32_t kPartBytes = 256 * 1024;
    // `count` bytes of a file from `offset` (both inside the file). `kept`: the part unpacked last by the same reader
    // (reads in small steps unpack each part once). Files that are not in parts are unpacked as a whole every time.
    struct KeptPart {
        const PackedFile* file = nullptr;
        size_t index = 0;
        std::vector<uint8_t> bytes;
    };
    bool readPart(const PackedFile& f, uint64_t offset, void* dst, size_t count, KeptPart& kept, std::string* error = nullptr) const;
    // Reads every file and compares it with its hash. False at the first damaged one.
    bool verify(std::string* error = nullptr) const;

    // "assets/maps/a.scene": the key find() compares (lower case ASCII, '/' separators, no "./" or trailing '/').
    static std::string key(std::string_view path);

private:
    ContentPackage() = default;
    bool readInto(const PackedFile& f, uint8_t* dst, std::string* error) const;
    bool readTable(std::string* error);  // the header and the table of contents of data_

    std::filesystem::path file_;
    std::string mountFolder_;
    std::vector<PackedFile> files_;    // sorted by key
    std::vector<std::string> keys_;    // key(files_[i].path)
    const uint8_t* data_ = nullptr;    // the mapped package
    uint64_t size_ = 0;
    bool owned_ = false;               // data_ is memory of openMemory(), not a mapped file
    void* mapping_ = nullptr;          // platform handles (see ContentPackage.cpp)
    void* handle_ = nullptr;
};

// What goes into a package and how it is written.
struct ContentPackageInput {
    struct File {
        std::filesystem::path source;  // the file on disk
        std::string path;              // its path in the package ('/' separators, relative to the mount folder)
        bool compress = true;          // false: always stored as it is
    };
    std::vector<File> files;
    std::string mountFolder;           // see ContentPackage::mountFolder()
    int level = 9;                     // zstd level (1 fast .. 19 small); unpacking is equally fast for all
    int threads = 0;                   // files compressed side by side (0: the CPU's threads)
};

struct ContentPackageStats {
    size_t files = 0, compressed = 0;  // compressed: files stored as zstd frames
    uint64_t bytes = 0;                // of the files
    uint64_t packedBytes = 0;          // the package file
};

// Writes `out` (through a temporary file, so a failed write leaves no half package). progress: files done, of all.
bool writeContentPackage(const ContentPackageInput& in, const std::filesystem::path& out, ContentPackageStats* stats = nullptr,
                         std::string* error = nullptr, const std::function<void(size_t, size_t)>& progress = {});

// True for files whose format is compressed already (sounds, images): packages store them as they are.
bool isCompressedFormat(const std::filesystem::path& file);

}  // namespace me

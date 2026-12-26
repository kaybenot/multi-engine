#pragma once
// The files the engine reads: loose files on disk, or files in content packages (.mepak, me/core/ContentPackage.h)
// mounted over a folder. Code that reads game content (assets, imported data, shaders, settings that ship with a
// game) asks here instead of opening the path itself, so the same code works in the editor (loose files) and in a
// packaged game build:
//
//   std::string text;
//   if (!vfs::read(path, text, &error)) ...                   // the whole file
//   if (auto file = vfs::open(path)) file->read(offset, ...)  // parts of it (a decoder streaming music)
//   for (const vfs::Entry& e : vfs::list(folder)) ...         // what a folder has
//
// Paths are the same absolute paths as on disk (<game>/Content/Assets/x.scene): a package mounted at <game>/Content
// answers for every path under it. A path a package does not have is looked for on disk, so a build can mix
// packages and loose files, and files written while the game runs (Saved/) are unaffected. Packages mounted later
// win over earlier ones (a patch package). Upper / lower case does not matter inside packages.
//
// Meshes that game code made (me/assets/RuntimeMeshes.h) are files in memory with paths of their own.
//
// Mounting happens before anything reads (a game build's start: GameRuntime::load); reading is safe from any thread.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace me {
class ContentPackage;
}

namespace me::vfs {

// A file opened for reading.
class File {
public:
    virtual ~File() = default;
    virtual uint64_t size() const = 0;
    // Copies up to `count` bytes from `offset`; returns how many (fewer at the end of the file).
    virtual size_t read(uint64_t offset, void* dst, size_t count) = 0;
    // All of its bytes when they are in memory (files in packages, but for big textures), else null. Valid while the File lives.
    virtual const uint8_t* data() const { return nullptr; }
};

struct Entry {
    std::string name;  // file or folder name
    bool directory = false;
    uint64_t size = 0;  // files
};

// Mounts a package at `folder` (empty: the folder the package's header names, relative to the package's own folder).
bool mount(const std::filesystem::path& package, const std::filesystem::path& folder = {}, std::string* error = nullptr);
// The same for a package that is open already (ContentPackage::openMemory).
bool mount(std::unique_ptr<ContentPackage> package, const std::filesystem::path& folder = {});
// Mounts every *.mepak in `dir` (sorted by name: Content.mepak before Content.patch1.mepak). Returns how many,
// -1 when one could not be opened (error says which).
int mountAll(const std::filesystem::path& dir, std::string* error = nullptr);
void unmountAll();
// Called when a file that was asked for is neither in a package nor on disk: a web game, which downloads the packages
// of its maps one by one, fetches the one that has the file (runtime/client/WebMaps.cpp). From any thread; null: none.
void setMissingHandler(std::function<void(const std::filesystem::path&)> handler);
// Files whose package comes later, by their full paths: list() names them (size 0), so the asset database knows the
// assets they are, and reading one before its package is there calls the missing handler. Replaces the ones before.
void expect(const std::vector<std::filesystem::path>& files);
// Changes with every mount: a file that was not there may be now.
uint32_t generation();
// Tells the handler (read() and open() do; code that looks whether a file exists before it reads it calls this).
void reportMissing(const std::filesystem::path& path);
// The mounted packages, in mount order.
std::vector<const ContentPackage*> mounted();
// The path is inside a folder a package is mounted at (its files cannot be written or watched).
bool isPacked(const std::filesystem::path& path);

bool exists(const std::filesystem::path& path);  // a file or a folder
bool isFile(const std::filesystem::path& path);
bool isDirectory(const std::filesystem::path& path);
// Bytes of a file; false when there is none.
bool fileSize(const std::filesystem::path& path, uint64_t& size);

bool read(const std::filesystem::path& path, std::string& out, std::string* error = nullptr);
bool read(const std::filesystem::path& path, std::vector<uint8_t>& out, std::string* error = nullptr);
// Null when there is no such file.
std::unique_ptr<File> open(const std::filesystem::path& path, std::string* error = nullptr);
// What a folder has: packed and loose entries together (a name in both: the package's), sorted by name.
std::vector<Entry> list(const std::filesystem::path& folder);
// Every file under a folder, recursively, as paths relative to it ('/' separators), sorted.
std::vector<std::string> listFiles(const std::filesystem::path& folder);

// A file as a std::istream, for readers written against streams: `vfs::IStream in(path); if (!in) ...` where the code
// had `std::ifstream in(path, std::ios::binary)`. The file is read into memory whole (no line ending translation).
class IStream : public std::istringstream {
public:
    explicit IStream(const std::filesystem::path& path, std::string* error = nullptr) {
        std::string bytes;
        if (vfs::read(path, bytes, error)) str(std::move(bytes));
        else setstate(std::ios::failbit);
    }
};

}  // namespace me::vfs

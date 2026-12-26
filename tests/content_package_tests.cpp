// Content packages (.mepak) and the virtual file system: writing, reading, damage, mounting over folders, patches,
// loose files beside packages, and a game's asset database read from a package (docs/design/content-packages.md).
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/ContentPackage.h"
#include "me/core/VirtualFiles.h"
#include "me/testing/Check.h"

using namespace me;
namespace fs = std::filesystem;

namespace {

void writeFile(const fs::path& file, const std::string& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes;
}

std::string readDisk(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string randomBytes(size_t n, uint32_t seed) {
    std::mt19937 rng(seed);
    std::string s(n, '\0');
    for (char& c : s) c = static_cast<char>(rng() & 0xFF);
    return s;
}

std::string repetitive(size_t n) {
    std::string s;
    while (s.size() < n) s += "{\"name\": \"stone wall\", \"hp\": 120, \"tags\": [\"wall\", \"stone\"]}\n";
    s.resize(n);
    return s;
}

// Every file under `dir` as input, paths relative to it.
ContentPackageInput inputOf(const fs::path& dir, const std::string& mount) {
    ContentPackageInput in;
    in.mountFolder = mount;
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.is_regular_file()) in.files.push_back({e.path(), e.path().lexically_relative(dir).generic_string(), true});
    return in;
}

void testRoundTrip(const fs::path& root) {
    const fs::path src = root / "src";
    const std::string big = repetitive(300000), noise = randomBytes(20000, 7), ogg = repetitive(9000);
    writeFile(src / "Assets/Maps/Town.scene", big);
    writeFile(src / "Assets/Noise.bin", noise);
    writeFile(src / "Assets/Music/theme.ogg", ogg);  // compressed already by its format: stored
    writeFile(src / "Assets/empty.txt", "");
    writeFile(src / "Assets/tiny.txt", "hi");
    ContentPackageInput in = inputOf(src, "Content");
    in.level = 3;
    in.threads = 3;
    ContentPackageStats stats;
    std::string error;
    size_t lastProgress = 0;
    CHECK(writeContentPackage(in, root / "Content.mepak", &stats, &error, [&](size_t done, size_t) { lastProgress = done; }));
    CHECK(error.empty());
    CHECK(stats.files == 5);
    CHECK(lastProgress == 5);
    CHECK(stats.compressed == 1);  // only the scene pays: noise does not compress, the .ogg and tiny files are stored
    CHECK(stats.packedBytes < stats.bytes);
    CHECK(!fs::exists(root / "Content.mepak.tmp"));

    auto pkg = ContentPackage::open(root / "Content.mepak", &error);
    CHECK(pkg != nullptr);
    if (!pkg) return;
    CHECK(pkg->mountFolder() == "Content");
    CHECK(pkg->files().size() == 5);
    CHECK(pkg->verify(&error));
    const PackedFile* scene = pkg->find("assets/maps/town.scene");  // case and separators do not matter
    const PackedFile* scene2 = pkg->find("Assets\\Maps\\Town.scene");
    const PackedFile* music = pkg->find("Assets/Music/theme.ogg");
    const PackedFile* empty = pkg->find("./Assets//empty.txt");
    CHECK(scene && scene == scene2 && music && empty);
    CHECK(!pkg->find("Assets/Maps"));  // folders are no files
    CHECK(!pkg->find("Assets/missing.txt"));
    if (scene && music && empty) {
        CHECK(scene->path == "Assets/Maps/Town.scene");  // spelled as written
        CHECK(scene->method == PackedMethod::Zstd && scene->packedSize < scene->size / 4);
        CHECK(music->method == PackedMethod::Stored);
        CHECK(music->offset % 4096 == 0);  // stored files of a page or more start on a page
        CHECK(pkg->storedBytes(*music) && std::memcmp(pkg->storedBytes(*music), ogg.data(), ogg.size()) == 0);
        CHECK(!pkg->storedBytes(*scene));
        std::string out;
        CHECK(pkg->read(*scene, out) && out == big);
        CHECK(pkg->read(*empty, out) && out.empty());
    }
}

// Big textures are packed in parts: some of the file is read without unpacking the rest, and all of it as before.
void testParts(const fs::path& root) {
    const fs::path src = root / "parts";
    std::string texture = repetitive(3 * ContentPackage::kPartBytes + 777);
    for (size_t i = 0; i < texture.size(); i += 1000) texture[i] = static_cast<char>(i / 1000);  // (no two parts alike)
    writeFile(src / "Imported/big.tex", texture);
    writeFile(src / "Imported/small.tex", texture.substr(0, 5000));
    writeFile(src / "Imported/noise.tex", randomBytes(2 * ContentPackage::kPartBytes, 3));
    writeFile(src / "Imported/other.mesh", texture);
    std::string error;
    CHECK(writeContentPackage(inputOf(src, "Library"), root / "Parts.mepak", nullptr, &error));
    auto pkg = ContentPackage::open(root / "Parts.mepak", &error);
    CHECK(pkg != nullptr);
    if (!pkg) return;
    CHECK(pkg->verify(&error));
    const PackedFile* big = pkg->find("Imported/big.tex");
    CHECK(big && big->method == PackedMethod::Zstd && big->packedSize < big->size / 4 && pkg->inParts(*big));
    CHECK(!pkg->inParts(*pkg->find("Imported/small.tex")) && !pkg->inParts(*pkg->find("Imported/other.mesh")));
    CHECK(pkg->find("Imported/noise.tex")->method == PackedMethod::Stored);
    ContentPackage::KeptPart kept;
    std::string part(100, '\0');
    CHECK(!pkg->readPart(*big, big->size - 10, part.data(), 11, kept, &error));
    CHECK(pkg->readPart(*big, big->size, part.data(), 0, kept, &error));

    CHECK(vfs::mount(std::move(pkg), root / "PartsGame/Library"));
    for (const char* name : {"big.tex", "small.tex", "noise.tex", "other.mesh"}) {
        const std::string whole = readDisk(src / "Imported" / name);
        auto file = vfs::open(root / "PartsGame/Library/Imported" / name);
        CHECK(file && file->size() == whole.size());
        if (!file) continue;
        std::string out;
        CHECK(vfs::read(root / "PartsGame/Library/Imported" / name, out) && out == whole);
        const size_t p = ContentPackage::kPartBytes;
        const std::pair<size_t, size_t> reads[] = {{0, 4}, {4, 4}, {p - 2, 4}, {p, p}, {10, 2 * p + 5}, {0, whole.size()}, {2 * p, p + 777}, {3 * p + 700, 77}, {3 * p + 700, 500}};
        for (const auto& [at, count] : reads) {
            const size_t there = at >= whole.size() ? 0 : std::min(count, whole.size() - at);
            out.assign(count, '#');
            CHECK(file->read(at, out.data(), count) == there);
            CHECK(there == 0 || out.compare(0, there, whole, at, there) == 0);
        }
    }
    vfs::unmountAll();
}

void testDamage(const fs::path& root) {
    std::string error;
    // a flipped byte in a compressed file: reading or verifying says so
    fs::copy_file(root / "Content.mepak", root / "Damaged.mepak", fs::copy_options::overwrite_existing);
    uint64_t sceneOffset = 0;
    {
        auto pkg = ContentPackage::open(root / "Content.mepak");
        CHECK(pkg != nullptr);
        if (!pkg) return;
        sceneOffset = pkg->find("Assets/Maps/Town.scene")->offset;
    }
    {
        std::fstream f(root / "Damaged.mepak", std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(static_cast<std::streamoff>(sceneOffset + 40));
        f.put('\x5A');
        f.seekp(static_cast<std::streamoff>(sceneOffset + 41));
        f.put('\xA5');
    }
    {
        auto damaged = ContentPackage::open(root / "Damaged.mepak", &error);
        CHECK(damaged != nullptr);  // the table of contents is fine
        if (damaged) CHECK(!damaged->verify(&error) && error.find("Town.scene") != std::string::npos);
    }  // closed: Windows cannot delete a mapped file

    // not a package, too short, cut off before its table of contents
    writeFile(root / "NotAPackage.mepak", std::string(100, 'x'));
    CHECK(!ContentPackage::open(root / "NotAPackage.mepak", &error) && error.find("not a content package") != std::string::npos);
    writeFile(root / "Short.mepak", "MEPAK");
    CHECK(!ContentPackage::open(root / "Short.mepak", &error));
    const std::string whole = readDisk(root / "Content.mepak");
    writeFile(root / "Cut.mepak", whole.substr(0, whole.size() - 10));
    CHECK(!ContentPackage::open(root / "Cut.mepak", &error) && error.find("damaged") != std::string::npos);
    CHECK(!ContentPackage::open(root / "Missing.mepak", &error));
    std::error_code ec;
    for (const char* name : {"Damaged.mepak", "NotAPackage.mepak", "Short.mepak", "Cut.mepak"}) CHECK(fs::remove(root / name, ec));

    // the same path twice (upper / lower case does not count): refused, and no file is left behind
    ContentPackageInput twice;
    twice.files = {{root / "src/Assets/tiny.txt", "a/B.txt", true}, {root / "src/Assets/tiny.txt", "A/b.txt", true}};
    CHECK(!writeContentPackage(twice, root / "Twice.mepak", nullptr, &error) && error.find("same path") != std::string::npos);
    ContentPackageInput missing;
    missing.files = {{root / "src/nope.txt", "nope.txt", true}};
    CHECK(!writeContentPackage(missing, root / "Missing.mepak", nullptr, &error));
    CHECK(!fs::exists(root / "Twice.mepak") && !fs::exists(root / "Missing.mepak") && !fs::exists(root / "Missing.mepak.tmp"));
}

void testMounting(const fs::path& root) {
    std::string error;
    const fs::path game = root / "game";
    fs::create_directories(game);
    fs::copy_file(root / "Content.mepak", game / "Content.mepak", fs::copy_options::overwrite_existing);
    // a patch: replaces one file, adds one
    const fs::path patchSrc = root / "patch";
    writeFile(patchSrc / "Assets/tiny.txt", "patched");
    writeFile(patchSrc / "Assets/New/added.txt", "new file");
    CHECK(writeContentPackage(inputOf(patchSrc, "Content"), game / "Content.patch1.mepak", nullptr, &error));
    // audio in a package of its own, mounted below the content folder
    const fs::path audioSrc = root / "audio";
    writeFile(audioSrc / "Sources/hit.wav", randomBytes(5000, 3));
    writeFile(audioSrc / "Mixer.json", "{\"buses\": []}");
    CHECK(writeContentPackage(inputOf(audioSrc, "Content/Audio"), game / "Audio.mepak", nullptr, &error));
    // a loose file next to the packages (written while the game runs)
    writeFile(game / "Saved/prefs.json", "{}");

    CHECK(vfs::mountAll(game, &error) == 3);
    CHECK(vfs::mounted().size() == 3);
    const fs::path content = game / "Content";
    CHECK(!fs::exists(content));  // nothing on disk
    CHECK(vfs::isDirectory(content) && vfs::isDirectory(content / "Assets") && vfs::isDirectory(content / "assets/MAPS"));
    CHECK(vfs::isDirectory(content / "Audio"));  // the folder of another package's mount
    CHECK(vfs::isFile(content / "Assets/Maps/Town.scene") && !vfs::isDirectory(content / "Assets/Maps/Town.scene"));
    CHECK(vfs::exists(content / "Audio/Sources/hit.wav"));
    CHECK(!vfs::exists(content / "Assets/nothing.txt"));
    CHECK(vfs::isPacked(content / "Assets/nothing.txt") && !vfs::isPacked(game / "Saved/prefs.json"));
    CHECK(vfs::isFile(game / "Saved/prefs.json"));  // disk beside the packages

    std::string text;
    CHECK(vfs::read(content / "Assets/tiny.txt", text) && text == "patched");  // the later package wins
    CHECK(vfs::read(content / "Assets/New/added.txt", text) && text == "new file");
    CHECK(!vfs::read(game / "Saved", text, &error) && error.find("is a folder") != std::string::npos);  // a folder on the disk
    CHECK(vfs::read(content / "Assets/Maps/Town.scene", text) && text == repetitive(300000));
    CHECK(vfs::read(game / "Saved/prefs.json", text) && text == "{}");
    CHECK(!vfs::read(content / "Assets", text, &error));  // a folder
    uint64_t size = 0;
    CHECK(vfs::fileSize(content / "Assets/Music/theme.ogg", size) && size == 9000);
    CHECK(!vfs::fileSize(content / "Assets/none", size));

    // what folders have: entries of every package, a patch's new folder, the audio mount
    auto names = [](const std::vector<vfs::Entry>& list) {
        std::string s;
        for (const vfs::Entry& e : list) s += e.name + (e.directory ? "/" : "") + ";";
        return s;
    };
    CHECK(names(vfs::list(content)) == "Assets/;Audio/;");
    CHECK(names(vfs::list(content / "Assets")) == "Maps/;Music/;New/;Noise.bin;empty.txt;tiny.txt;");
    CHECK(names(vfs::list(content / "Audio")) == "Mixer.json;Sources/;");
    const std::vector<std::string> all = vfs::listFiles(content);
    CHECK(all.size() == 8);
    CHECK(std::find(all.begin(), all.end(), "Audio/Sources/hit.wav") != all.end());
    CHECK(std::find(all.begin(), all.end(), "Assets/Maps/Town.scene") != all.end());

    // parts of a file: stored ones are read in place, compressed ones are unpacked when opened
    auto music = vfs::open(content / "Assets/Music/theme.ogg");
    CHECK(music && music->size() == 9000 && music->data());
    if (music) {
        char part[10] = {};
        CHECK(music->read(8995, part, 10) == 5);  // the end of the file
        CHECK(std::memcmp(part, repetitive(9000).data() + 8995, 5) == 0);
        CHECK(music->read(9000, part, 10) == 0);
    }
    auto scene = vfs::open(content / "Assets/Maps/Town.scene");
    CHECK(scene && scene->size() == 300000);
    if (scene) {
        std::string part(64, '\0');
        CHECK(scene->read(1000, part.data(), 64) == 64 && part == repetitive(300000).substr(1000, 64));
    }
    auto loose = vfs::open(game / "Saved/prefs.json");
    CHECK(loose && loose->size() == 2 && !loose->data());
    CHECK(!vfs::open(content / "Assets/none.txt"));

    // a stream over a file, as readers written against std::istream use it
    vfs::IStream in(content / "Audio/Mixer.json");
    std::string word;
    CHECK(in && (in >> word) && word == "{\"buses\":");
    vfs::IStream none(content / "nothing.json");
    CHECK(!none);
}

// A game's asset database from a package: ids from the packed .meta files, nothing written.
void testAssetDatabase(const fs::path& root) {
    const fs::path project = root / "project";
    writeFile(project / "Assets/Data/items.json", "\xEF\xBB\xBF{\"sword\": 3}");
    writeFile(project / "Assets/Data/items.json.meta", "{\"guid\": \"00000000000000a1\", \"type\": \"text\"}");
    writeFile(project / "Assets/Data.meta", "{\"guid\": \"00000000000000a2\", \"type\": \"folder\"}");
    writeFile(project / "Assets/Maps/Town.cells/0_0.cell", "{}");  // a streaming map's cells: data, not assets
    writeFile(project / "Assets/Maps.meta", "{\"guid\": \"00000000000000a3\", \"type\": \"folder\"}");
    writeFile(project / "Assets/nometa.txt", "x");  // no .meta: a packed build cannot make one
    writeFile(project / "Library/Imported/00000000000000a1.mesh", "mesh");
    std::string error;
    const fs::path game = root / "game2";
    CHECK(writeContentPackage(inputOf(project, "Content"), game / "Content.mepak", nullptr, &error));
    CHECK(vfs::mount(game / "Content.mepak", {}, &error));

    AssetDatabase db;
    CHECK(db.open(game / "Content", &error));
    CHECK(db.readOnly());
    const AssetInfo* items = db.find(0xa1);
    CHECK(items && items->type == AssetType::Text && items->relative == "Assets/Data/items.json");
    CHECK(db.find(0xa2) && db.find(0xa2)->type == AssetType::Folder);
    std::string text;
    CHECK(db.readText(0xa1, text) && text == "{\"sword\": 3}");
    CHECK(db.list(AssetType::Text, "Assets/Data").size() == 1);
    const AssetInfo* nometa = db.findByPath(game / "Content/Assets/nometa.txt");  // an id from its path
    CHECK(nometa && nometa->id != 0 && !isBuiltinAsset(nometa->id));
    CHECK(!fs::exists(game / "Content"));  // no folders, no .meta files were written
    CHECK(vfs::isFile(db.importedPath(0xa1, ".mesh")));

    // the asset manager loads from the package like from disk (and the file never changes)
    struct Blob {
        std::string bytes;
    };
    AssetManager& am = AssetManager::instance();
    setActiveAssets(&db);
    am.registerLoader<Blob>([](const fs::path& file, std::string* err) -> std::shared_ptr<Blob> {
        auto b = std::make_shared<Blob>();
        return vfs::read(file, b->bytes, err) ? b : nullptr;
    });
    auto blob = am.get<Blob>(0xa1);
    CHECK(blob && blob->bytes.size() == 15);
    CHECK(am.fileStamp(items->path) != 0);  // a packed file is there (0 would mean "no file")
    blob.reset();
    am.unregisterLoader<Blob>();
    setActiveAssets(nullptr);
    db.close();
}

// A web game: packages from memory, mounted one by one while the game runs, and files asked for before theirs came.
void testDownloaded(const fs::path& root) {
    const fs::path src = root / "late", game = root / "web";
    writeFile(src / "Library/Imported/00000000000000d1.bin", "a wall of the second map");
    std::string error;
    CHECK(writeContentPackage(inputOf(src, "Content"), root / "late.mepak", nullptr, &error));
    const std::string bytes = readDisk(root / "late.mepak");
    fs::remove(root / "late.mepak");
    const auto inMemory = [](const std::string& b) {
        void* copy = std::malloc(b.size());
        std::memcpy(copy, b.data(), b.size());
        return copy;
    };

    std::vector<fs::path> missing;
    vfs::setMissingHandler([&](const fs::path& file) { missing.push_back(file); });
    AssetDatabase db;
    fs::create_directories(game / "Content");
    vfs::expect({game / "Content/Audio/late.ogg"});  // named before it is there
    CHECK(vfs::list(game / "Content/Audio").size() == 1 && vfs::list(game / "Content/Audio")[0].name == "late.ogg" && vfs::list(game / "Content").empty());
    const uint32_t generation = vfs::generation();
    CHECK(db.open(game / "Content", &error));
    struct Wall {
        std::string bytes;
    };
    AssetManager& am = AssetManager::instance();
    setActiveAssets(&db);
    am.registerLoader<Wall>([](const fs::path& file, std::string* err) -> std::shared_ptr<Wall> {
        auto w = std::make_shared<Wall>();
        return vfs::read(file, w->bytes, err) ? w : nullptr;
    }, nullptr, {.importedExtension = ".bin"});
    const fs::path wall = game / "Content/Library/Imported/00000000000000d1.bin";
    std::string text;
    CHECK(!vfs::read(wall, text) && missing.size() == 1 && missing[0] == wall);
    missing.clear();
    AssetRef<Wall> ref = am.load<Wall>(0xd1);  // asked for before it is there
    for (int i = 0; i < 500 && ref.state() == AssetState::Loading; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(ref.state() == AssetState::Failed && !missing.empty() && missing[0].filename() == wall.filename());  // (the database's root has links resolved)

    CHECK(!ContentPackage::openMemory(inMemory(bytes.substr(0, bytes.size() / 2)), bytes.size() / 2, game / "Map.Second.mepak", &error) && !error.empty());
    auto package = ContentPackage::openMemory(inMemory(bytes), bytes.size(), game / "Map.Second.mepak", &error);
    CHECK(package && package->files().size() == 1);
    CHECK(vfs::mount(std::move(package)) && vfs::generation() != generation);  // over <the package's folder>/Content
    missing.clear();
    CHECK(vfs::read(wall, text) && text == "a wall of the second map" && missing.empty());
    am.retryFailed();
    for (int i = 0; i < 500 && ref.state() != AssetState::Ready; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(ref.get() && ref.get()->bytes == "a wall of the second map");
    vfs::setMissingHandler(nullptr);
    CHECK(!vfs::read(game / "Content/none.bin", text) && missing.empty());
    ref = {};
    am.unregisterLoader<Wall>();
    setActiveAssets(nullptr);
    db.close();
    vfs::unmountAll();
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "me_content_package_tests";
    std::error_code start;
    fs::remove_all(root, start);
    fs::create_directories(root, start);
    try {
        testRoundTrip(root);
        testParts(root);
        testDamage(root);
        testMounting(root);
        testAssetDatabase(root);
        testDownloaded(root);
    } catch (const std::exception& e) {  // a failure, not an abort (a dialog that waits on Windows)
        CHECK(!"exception");
        std::printf("  exception: %s\n", e.what());
    }
    vfs::unmountAll();
    CHECK(vfs::mounted().empty());
    std::error_code ec;
    fs::remove_all(root, ec);  // (an exception here would end in an abort dialog on Windows, not a failure)
    CHECK(!ec);
    return me::testing::report("content_package_tests");
}

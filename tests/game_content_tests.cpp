// The content of a finished game build put into packages (me/runtime/GameContent.h): the packages of every build, and
// what a web build keeps apart for each map (docs/design/web-builds.md, docs/design/content-packages.md). And how an
// error of a starting game gets out of the client's run.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../runtime/client/ClientRun.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/ContentPackage.h"
#include "me/core/VirtualFiles.h"
#include "me/runtime/GameContent.h"
#include "me/testing/Check.h"

// The last step of a game build (Player > Pack content): a side's Content/, Content/Audio/ and shaders/ become
// Content.mepak, Audio.mepak and Shaders.mepak, the loose folders go, and the game reads the same paths through them.
static void testGamePackaging() {
    namespace fs = std::filesystem;
    const fs::path side = fs::temp_directory_path() / "me_game_content_tests_packaging" / "Game";
    std::error_code ec;
    fs::remove_all(side.parent_path(), ec);
    auto write = [](const fs::path& file, const std::string& text) {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    };
    std::string scene;
    for (int i = 0; i < 2000; ++i) scene += "{\"name\": \"tree\", \"position\": [1, 2, 3]},\n";
    write(side / "Content/Assets/Maps/Town.scene", scene);
    write(side / "Content/Assets/Maps/Town.scene.meta", "{\"guid\": \"00000000000000b1\"}");
    write(side / "Content/Library/Imported/00000000000000b1.mesh", std::string(5000, 'm'));
    std::string wav = "RIFF";
    wav += std::string(8000, '\0');  // silence: zstd would shrink it, the audio package stores it
    write(side / "Content/Audio/Sources/hit.wav", wav);
    write(side / "Content/Audio/Events/Hit.audioevent", std::string(400, ' ') + "{}");
    write(side / "shaders/mesh.vsMain.spv", std::string(3000, 's'));
    write(side / "game.json", "{}");
    // a map's own sounds in a package of their own (Content/Packs.json, me.audio's sound banks); a package that
    // would land outside the side's folder is not made
    write(side / "Content/Audio/Sources/Forest/wind.wav", wav);
    write(side / "Content/Audio/Sources/Forest/wind.wav.meta", "{\"guid\": \"00000000000000c1\"}");
    write(side / "Content/Packs.json", R"({"packs": [
        {"file": "Audio.Forest.mepak", "mount": "Content/Audio", "files": ["Sources/Forest/wind.wav", "Sources/Forest/wind.wav.meta", "Sources/gone.wav"]},
        {"file": "../Outside.mepak", "mount": "Content/Audio", "files": ["Sources/hit.wav"]}]})");
    std::vector<std::string> lines;
    std::string error;
    CHECK(me::packGameContent(side, {.level = 3}, [&](const std::string& l) { lines.push_back(l); }, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    CHECK(lines.size() == 4);
    CHECK(fs::exists(side / "Content.mepak") && fs::exists(side / "Audio.mepak") && fs::exists(side / "Shaders.mepak"));
    CHECK(fs::exists(side / "Audio.Forest.mepak") && !fs::exists(side.parent_path() / "Outside.mepak"));
    if (auto forest = me::ContentPackage::open(side / "Audio.Forest.mepak")) {
        CHECK(forest->mountFolder() == "Content/Audio" && forest->files().size() == 2 && forest->find("Sources/Forest/wind.wav"));
    } else {
        CHECK(false);
    }
    if (auto audio = me::ContentPackage::open(side / "Audio.mepak")) CHECK(!audio->find("Sources/Forest/wind.wav") && audio->find("Sources/hit.wav"));
    if (auto content = me::ContentPackage::open(side / "Content.mepak")) CHECK(!content->find("Packs.json"));
    CHECK(!fs::exists(side / "Content") && !fs::exists(side / "shaders"));
    CHECK(fs::exists(side / "game.json"));  // the rest of the folder stays
    if (auto audio = me::ContentPackage::open(side / "Audio.mepak")) {
        CHECK(audio->mountFolder() == "Content/Audio");
        const me::PackedFile* hit = audio->find("Sources/hit.wav");
        const me::PackedFile* event = audio->find("Events/Hit.audioevent");
        CHECK(hit && hit->method == me::PackedMethod::Stored);
        CHECK(event && event->method == me::PackedMethod::Zstd);
    } else {
        CHECK(false);
    }
    CHECK(me::vfs::mountAll(side, &error) == 4);
    std::string text;
    CHECK(me::vfs::read(side / "Content/Assets/Maps/Town.scene", text) && text == scene);
    CHECK(me::vfs::read(side / "Content/Audio/Sources/hit.wav", text) && text == wav);
    CHECK(me::vfs::read(side / "Content/Audio/Sources/Forest/wind.wav", text) && text == wav);  // two packages, one folder
    CHECK(me::vfs::isFile(side / "shaders/mesh.vsMain.spv"));
    me::AssetDatabase db;
    CHECK(db.open(side / "Content", &error) && db.readOnly() && db.find(0xb1) && db.find(0xc1));
    db.close();
    me::vfs::unmountAll();
    fs::remove_all(side.parent_path(), ec);
}

// The game client's run (runtime/client/ClientRun.h): what goes wrong before the first frame must come out too. It was
// kept in the coroutine nobody resumed again: the game ended with code 0 and said nothing.
static void testClientRun() {
    const auto run = [](int frames, bool fails) -> me::ClientRun {
        for (int i = 0; i < frames; ++i) co_await me::NextFrame{};
        if (fails) throw std::runtime_error("no luck");
        co_return 7;
    };
    const auto play = [](me::ClientRun r) -> std::string {
        try {
            while (!r.done()) r.resume();
            return std::to_string(r.result());
        } catch (const std::exception& e) {
            return e.what();
        }
    };
    CHECK(play(run(0, false)) == "7" && play(run(3, false)) == "7");
    CHECK(play(run(0, true)) == "no luck" && play(run(3, true)) == "no luck");
}

// The strings of an assembly as the C# compiler stores them: "#US" in the metadata, UTF-16 with a length in front.
static std::string assemblyWith(const std::vector<std::string>& strings, const std::string& code) {
    const auto u32 = [](std::string& out, uint32_t v) {
        for (int i = 0; i < 4; ++i) out += static_cast<char>(v >> (8 * i) & 0xFF);
    };
    const auto u16 = [](std::string& out, uint32_t v) {
        for (int i = 0; i < 2; ++i) out += static_cast<char>(v >> (8 * i) & 0xFF);
    };
    std::string heap(1, '\0');
    for (const std::string& s : strings) {
        const size_t bytes = s.size() * 2 + 1;
        if (bytes < 0x80) {
            heap += static_cast<char>(bytes);
        } else {
            heap += static_cast<char>(0x80 | bytes >> 8);
            heap += static_cast<char>(bytes & 0xFF);
        }
        for (const char c : s) {
            heap += c;
            heap += '\0';
        }
        heap += '\0';
    }
    std::string metadata = "BSJB";
    u16(metadata, 1);
    u16(metadata, 1);
    u32(metadata, 0);
    u32(metadata, 12);
    metadata += std::string("v4.0.30319\0\0", 12);
    u16(metadata, 0);
    u16(metadata, 1);  // one stream
    u32(metadata, static_cast<uint32_t>(metadata.size() + 12));
    u32(metadata, static_cast<uint32_t>(heap.size()));
    metadata += std::string("#US\0", 4);
    return "MZ" + std::string(62, '\0') + code + metadata + heap;
}

// What only one map uses: found from the files' references, wherever the ids are.
static void testMapContent() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_game_content_tests_maps", side = root / "Game";
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto write = [&](const std::string& file, const std::string& text) {
        fs::create_directories((side / file).parent_path());
        std::ofstream(side / file, std::ios::binary) << text;
    };
    const auto asset = [&](const std::string& file, const std::string& id, const std::string& type, const std::string& text) {
        write("Content/" + file, text);
        write("Content/" + file + ".meta", "{\"guid\": \"" + id + "\", \"type\": \"" + type + "\"}");
    };
    const auto imported = [&](const std::string& id, const std::string& extension, const std::string& bytes) {
        write("Content/Library/Imported/" + id + extension, bytes);
    };
    const auto scene = [](const std::vector<std::string>& ids) {
        std::string s = "{\"version\": 3, \"entities\": [";
        for (const std::string& id : ids) s += "{\"mesh\": \"" + id + "\"},";
        s.back() = ']';
        return s + "}";
    };
    write("game.json", R"({"name": "Maps", "startupScene": "Assets/Town.scene", "settings": {"Maps": {
        "maps": ["00000000000a0001", "00000000000a0002", "00000000000a0003"], "defaultMap": "00000000000a0001"},
        "Player": {"icon": "00000000000b0008"}}})");
    asset("Assets/Town.map", "00000000000a0001", "map", R"({"version": 1, "scenes": ["Assets/Town.scene"]})");
    asset("Assets/Cave.map", "00000000000a0002", "map", R"({"version": 1, "scenes": ["Assets/Cave.scene"], "loadingScreen": "00000000000e0001"})");
    // the picture while the cave is downloaded: with what comes first, though the cave's scene uses its texture too
    asset("Assets/Cave.meui", "00000000000e0001", "ui document", R"({"image": "00000000000e0002"})");
    imported("00000000000e0002", ".tex", "MTEX of the loading screen");
    asset("Assets/Peak.map", "00000000000a0003", "map", R"({"version": 1, "scenes": ["Assets/Peak.scene"]})");
    //                    1: Town only, 2: Cave only, 3: Cave and Peak, 4: through a prefab of Peak's, 5: named by code,
    //                    6: a number in code, 7: nobody, 8: game.json, 9: Town and Cave
    asset("Assets/Town.scene", "00000000000a0011", "scene", scene({"00000000000b0001", "00000000000b0009"}));
    asset("Assets/Cave.scene", "00000000000a0012", "scene",
          scene({"00000000000b0002", "00000000000b0003", "00000000000b0005", "00000000000b0006", "00000000000b0008", "00000000000b0009", "00000000000c0001", "00000000000e0002"}));
    asset("Assets/Peak.scene", "00000000000a0013", "scene", scene({"00000000000b0003", "00000000000c0002", "00000000000c0003"}));
    asset("Assets/Tree.prefab", "00000000000c0002", "prefab", scene({"00000000000b0004"}));
    asset("Audio/Drip.audioevent", "00000000000c0001", "audio event", scene({"00000000000c0011"}));
    asset("Audio/Wind.audioevent", "00000000000c0003", "audio event", scene({"00000000000c0012"}));
    asset("Audio/drip.wav", "00000000000c0011", "audio", "RIFF drip");
    asset("Audio/wind.wav", "00000000000c0012", "audio", "RIFF wind");
    for (int i = 1; i <= 9; ++i) {
        const std::string id = "00000000000b000" + std::to_string(i);
        imported(id, ".mesh", "MEMH mesh " + std::to_string(i));
    }
    // a mesh whose parts name their materials with the id's 8 bytes; the material names a texture
    imported("00000000000b0002", ".mesh", std::string("MEMH") + std::string("\x01\x00\x0d\x00\x00\x00\x00\x00", 8) + "...");
    imported("00000000000d0001", ".mat", R"({"properties": {"_BaseMap": "00000000000d0002"}})");
    imported("00000000000d0002", ".tex", "MTEX of the cave");
    // the code names an asset with a string and another one with a number
    write("Managed/Game.Client.dll", assemblyWith({"hello", "00000000000b0005"}, std::string("\x21\x06\x00\x0b\x00\x00\x00\x00\x00", 9)));
    write("Managed/Engine.Managed.dll", assemblyWith({"00000000000b0002"}, ""));  // (not the game's code)

    const std::vector<std::string> strings = me::assemblyStrings(assemblyWith({"Assets/Zamek", std::string(300, 'x')}, "code"));
    CHECK(strings.size() == 2 && strings[0] == "Assets/Zamek" && strings[1] == std::string(300, 'x'));
    CHECK(me::assemblyStrings("MZ and nothing else").empty() && me::assemblyStrings("").empty());

    me::MapContent found;
    std::string error;
    CHECK(me::findMapContent(side, found, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    const std::string at = "Content/Library/Imported/";
    CHECK(found.files.size() == 2 && !found.files.count("Town"));
    CHECK(found.files["Cave"] ==
          (std::vector<std::string>{"Content/Audio/drip.wav", at + "00000000000b0002.mesh", at + "00000000000d0002.tex"}));
    CHECK(found.files["Peak"] == (std::vector<std::string>{"Content/Audio/wind.wav", at + "00000000000b0004.mesh"}));
    CHECK(found.unreferenced == std::vector<std::string>{at + "00000000000b0007.mesh"});
    for (const auto& [map, files] : found.files)
        for (const std::string& file : files) std::printf("  %s: %s\n", map.c_str(), file.c_str());

    // packed: a package for each map beside the common ones, and the lists the page and the client read
    CHECK(me::packGameContent(side, {.level = 3, .perMap = true}, nullptr, &error));
    CHECK(fs::exists(side / "Map.Cave.mepak") && fs::exists(side / "Map.Peak.mepak") && !fs::exists(side / "Map.Town.mepak"));
    std::ifstream list(side / me::kMapPackagesFile, std::ios::binary);
    const std::string packages((std::istreambuf_iterator<char>(list)), std::istreambuf_iterator<char>());
    CHECK(packages.find("Map.Cave.mepak\tCave\n") != std::string::npos && packages.find("Map.Peak.mepak\tPeak\n") != std::string::npos);
    list.close();
    std::string text;
    CHECK(me::vfs::mount(side / "Content.mepak", {}, &error) && me::vfs::mount(side / "Audio.mepak", {}, &error));
    CHECK(!me::vfs::isFile(side / (at + "00000000000b0002.mesh")) && !me::vfs::isFile(side / "Content/Audio/drip.wav"));
    CHECK(me::vfs::isFile(side / "Content/Audio/drip.wav.meta") && me::vfs::isFile(side / (at + "00000000000b0003.mesh")));  // (what it is, is known)
    CHECK(me::vfs::read(side / "Content" / me::kMapFilesFile, text) && text.find(at + "00000000000d0002.tex\tMap.Cave.mepak\n") != std::string::npos);
    CHECK(me::vfs::mount(side / "Map.Cave.mepak", {}, &error));
    CHECK(me::vfs::read(side / (at + "00000000000d0002.tex"), text) && text == "MTEX of the cave");
    CHECK(me::vfs::read(side / "Content/Audio/drip.wav", text) && text == "RIFF drip");
    me::vfs::unmountAll();
    fs::remove_all(root, ec);
}

int main() {
    testGamePackaging();
    testMapContent();
    testClientRun();
    return me::testing::report("game_content_tests");
}

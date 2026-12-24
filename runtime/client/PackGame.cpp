// me_pack_game: a game's client folder packed the way the editor's build packs it (me/runtime/GameContent.h), for the web
// smoke test, which makes its game without the editor.
//
//   me_pack_game <folder> [--per-map] [--level N]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "me/runtime/GameContent.h"

int main(int argc, char** argv) {
    me::GameContentOptions options;
    const char* folder = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--per-map") == 0) options.perMap = true;
        else if (std::strcmp(argv[i], "--level") == 0 && i + 1 < argc) options.level = std::atoi(argv[++i]);
        else folder = argv[i];
    }
    if (!folder) {
        std::printf("me_pack_game <folder> [--per-map] [--level N]\n");
        return 1;
    }
    std::string error;
    if (!me::packGameContent(folder, options, [](const std::string& line) { std::printf("%s\n", line.c_str()); }, &error)) {
        std::printf("ERROR: %s\n", error.c_str());
        return 1;
    }
    return 0;
}

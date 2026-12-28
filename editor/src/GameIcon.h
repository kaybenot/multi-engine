#pragma once
// The icon of a built game, made from one picture of the project (Project Settings > Player > Icon):
//
//   Windows  the icon resource of <Game>.exe, in every size Windows asks for: Explorer, the taskbar, the window
//   macOS    the icon the Finder shows for the executable + icon.png for the Dock
//   Linux    icon.png next to the game, which its window takes (executables have no icons there)
//   Web      icon.png of the site: the browser's tab, bookmarks, a phone's home screen
//
// buildGame() puts them into the build; the game client loads icon.png when there is one (runtime/client/main.cpp).
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace me::editor {

inline constexpr const char* kGameIconFile = "icon.png";
inline constexpr int kGameIconFullSize = 256;  // the largest size Windows shows: a smaller picture is enlarged

// A square picture, RGBA rows from the top.
struct IconPicture {
    int size = 0;
    std::vector<uint8_t> rgba;
};

// Reads a .png, .jpg, .tga, .bmp or .hdr file; one that is not square gets transparent margins.
bool readIcon(const std::filesystem::path& file, IconPicture& out, std::string* error);
// The picture in another size: every pixel is the average of what it covers, so small icons stay smooth and an
// enlarged pixel drawing keeps its edges.
IconPicture scaledIcon(const IconPicture& picture, int size);
bool writeIconPng(const IconPicture& picture, const std::filesystem::path& file, std::string* error);

// The icon as a Windows executable stores it: the pictures (RT_ICON, ids 1, 2, ... in this order) and the directory
// that lists them (RT_GROUP_ICON).
struct IconResources {
    std::vector<uint8_t> group;
    std::vector<std::vector<uint8_t>> images;
};
bool iconResources(const IconPicture& picture, IconResources& out, std::string* error);

// Gives an executable its icon (the editor's own platform: Windows and macOS; true and nothing to do on Linux).
bool setExecutableIcon(const std::filesystem::path& executable, const IconPicture& picture, std::string* error);

}  // namespace me::editor

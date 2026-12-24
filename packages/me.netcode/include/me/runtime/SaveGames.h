#pragma once
// Saved games in slots (docs/design/singleplayer.md, C#: SaveGames): the whole state of a server
// (ServerHost::captureState / restoreState) in one file per slot.
//
//   <folder>/<slot>.mesave     line 1: the header (JSON): format, version, slot, title, date, map,
//                              engine version, schema hash, simulated time, thumbnail (base64 PNG)
//                              line 2: the state (JSON, see ServerHost::captureState)
//   <folder>/<slot>.mesave.bak the previous version (written before the new one replaces it)
//
// The folder: the player's user folder next to Prefs (Saves/), Saved/Saves of a portable game or of
// a dedicated server, Saved/SaveGames of the project in the editor. C# chooses it (it knows where
// Prefs are) and sets it at start (setSaveGameFolder).
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace me {

inline constexpr int kSaveGameVersion = 1;
inline constexpr const char* kSaveGameExtension = ".mesave";

struct SaveGameInfo {
    std::string slot;
    std::string title;
    std::string date;           // ISO 8601, UTC ("2026-11-15T10:20:30Z")
    std::string map;            // where the player was (the first player's map)
    std::string engineVersion;
    uint64_t schemaHash = 0;    // of the components it was saved with
    double simulationTime = 0;  // simulated seconds of the longest running map instance
    bool thumbnail = false;
    bool sameVersion = true;    // saved with the components of the running game
    uint64_t bytes = 0;
    nlohmann::json toJson() const;
};

// The components of the running game (ServerHost and GameSession set it): saves made with others are
// another version of the game (SaveGameInfo::sameVersion). 0: unknown, every save counts as the same.
void setSaveGameSchema(uint64_t schemaHash);

void setSaveGameFolder(const std::filesystem::path& folder);
const std::filesystem::path& saveGameFolder();  // empty until set

// Letters, digits, '-', '_', '.', ' ' (not at the ends), at most 64: a file name on every system.
bool isValidSlotName(std::string_view slot);
std::filesystem::path saveGamePath(std::string_view slot);

// Atomic: written next to the file, the old one kept as .bak, then renamed into place.
bool writeSaveGame(std::string_view slot, const nlohmann::json& header, const nlohmann::json& state, std::string* error);
// The header and (state != null) the state; a damaged file falls back to its .bak (warning logged).
bool readSaveGame(std::string_view slot, nlohmann::json* header, nlohmann::json* state, std::string* error);
bool saveGameExists(std::string_view slot);
bool deleteSaveGame(std::string_view slot);  // the file and its .bak
// Moves a slot's files that cannot be loaded out of the way, so that saving into the slot does not replace them: they stay
// in the folder as <slot><extension>.unreadable (.unreadable2, ...). The new file, empty when there was nothing to move.
std::filesystem::path setAsideSaveGame(std::string_view slot);
std::vector<SaveGameInfo> listSaveGames();   // newest first
std::string latestSaveGame();                // the newest slot, "" if none

// "2026-11-15T10:20:30Z" of now.
std::string utcTimestamp();

}  // namespace me

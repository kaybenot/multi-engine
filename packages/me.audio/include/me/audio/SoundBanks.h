#pragma once
// Sound banks: the audio of each map of a game, worked out when the game is built.
//
// A map's bank is every audio event its scenes, cells and the prefabs they place refer to (AudioEmitter, ...), with
// the events those nest, and every sound they play. A game build writes the banks into Audio/Banks.json and puts
// the sounds that only one map plays into a content package of that map (Audio.<Map>.mepak, the same Content/Audio
// folder when mounted); sounds several maps share stay in Audio.mepak. Every package is mounted when the game
// starts, so any event plays anywhere (also one a script starts that no scene names): a bank is what is decoded
// ahead, not what can be heard. A client loads the bank of the map the server puts it in (AudioSystem, the sounds
// decoded in the background and kept) and lets go of the last map's; C# can load more (Audio.LoadBank).
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/audio/AudioEvent.h"

namespace me::audio {

struct SoundBank {
    std::string name;             // the map's name
    std::vector<AssetId> events;  // with the events they nest, sorted
    std::vector<AssetId> sounds;  // every sound of those events, sorted
    std::vector<AssetId> files;   // other files of the map in Audio/ (baked acoustics), sorted
    std::string pack;             // the content package of what only this map uses ("" none: all is shared)
};

struct SoundBanks {
    static constexpr int kVersion = 1;
    std::vector<SoundBank> banks;  // sorted by name

    const SoundBank* find(std::string_view name) const;
    nlohmann::json toJson() const;
    static SoundBanks fromJson(const nlohmann::json& j);
};

// The file in an Audio/ folder (a build's Content/Audio).
inline constexpr const char* kSoundBanksFile = "Banks.json";

// Banks from what each map refers to (mapRefs: the map's name -> the audio events, sounds and other Audio/ files its
// scenes name, in any order). `event` reads an event (null: not an event). Sounds and files only one map uses get
// that map's pack ("Audio.<Map>.mepak", characters a file name cannot have replaced by '_'); `exclusive` gets
// them, per map.
SoundBanks computeSoundBanks(const std::map<std::string, std::vector<AssetId>>& mapRefs,
                             const std::function<std::shared_ptr<const AudioEventDesc>(AssetId)>& event,
                             std::map<std::string, std::vector<AssetId>>* exclusive = nullptr);

// "Audio.<name>.mepak" with what a file name cannot hold made '_'.
std::string soundBankPackName(const std::string& map);

}  // namespace me::audio

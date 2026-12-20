#pragma once
// Instruments from other formats into the sampler's zones: SFZ (a sensible subset: regions, groups and globals with
// sample, key ranges, root key, velocity ranges, tune, volume, loops, round robin, choke groups) and SoundFont 2
// (through TinySoundFont, MIT: a preset's regions, their samples written out as WAV files). The sounds go into the
// project's Audio/Sources/<name>/, so they are sounds of the project like any other.
#include <filesystem>
#include <string>
#include <vector>

#include "me/audio/music/Instruments.h"

namespace me::audio {

struct ImportedZone {
    std::filesystem::path file;  // the sound in Audio/Sources (the zone's `sound` is set once the assets know it)
    SamplerZone zone;
};

// An .sfz file: its samples copied to `destination` (Audio/Sources/<name>), a zone per region.
bool importSfz(const std::filesystem::path& sfz, const std::filesystem::path& destination, std::vector<ImportedZone>& out, std::string* error = nullptr);
// The presets of a SoundFont ("000:000 Piano").
std::vector<std::string> soundFontPresets(const std::filesystem::path& sf2);
// A preset of a SoundFont: its regions' samples written to `destination` as WAV files, a zone per region.
bool importSoundFont(const std::filesystem::path& sf2, int preset, const std::filesystem::path& destination, std::vector<ImportedZone>& out,
                     std::string* error = nullptr);
// A key from SFZ text: a number ("60") or a note name ("c4", "C#3", "eb2"); -1 when it is neither.
int parseKey(const std::string& text);

}  // namespace me::audio

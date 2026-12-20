#pragma once
// Imported animation converted to Studio clips (docs/design/animation-studio.md, 2.5). With the model setting on
// (the default, in every project), each take of a model becomes a .clip in "<Model> Animations/" next to the model:
// keys reduced within a tolerance, events and markers kept, the take recorded in "source". The model's compiled clip
// set then plays those clips, so editing a converted clip changes what `Animation.Play(entity, "Run")` plays.
// A new import regenerates clips nobody edited; an edited clip is kept and marked when its take changed.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/animation/AnimationClip.h"
#include "me/animation/ClipSource.h"
#include "me/animation/ClipTools.h"

namespace me::anim {

// The model setting: meta "animation": {"convert": false} turns conversion off (on when missing).
bool convertsTakes(const nlohmann::json& modelMeta);
// A hash of an imported take (its keys, events, markers, length, flags).
uint64_t takeHash(const AnimationClip& take);
// A hash of a clip's content, leaving out "source" and "region" (which the tools rewrite).
uint64_t clipContentHash(const ClipSource& clip);
// Whether a converted clip was edited since it was written (its content no longer matches source.clipHash).
bool clipEdited(const ClipSource& clip);
// A take as a Studio clip: a key per frame reduced within the tolerances, "source" filled in (clipHash too).
ClipSource convertTake(const AnimationClip& take, uint64_t model, const ReduceSettings& settings = {});
// Where a model's converted clips live: "<model folder>/<Model> Animations".
std::filesystem::path convertedFolder(const std::filesystem::path& modelFile);
// A take name as a file name (characters a file name cannot hold become '_').
std::string takeFileName(const std::string& take);

struct ConvertReport {
    int written = 0;  // new or regenerated clips
    int kept = 0;     // edited clips kept as they are
    int stale = 0;    // of those, the ones whose take changed (pendingTakeHash set)
    std::vector<std::filesystem::path> files;  // every converted clip of the model
    std::vector<std::string> warnings;
};
// For the importer: writes the converted clips of a model's takes and fills `play` with what the model plays (each
// take replaced by its compiled clip; a take whose clip cannot be compiled plays as imported).
ConvertReport convertModelTakes(const std::filesystem::path& modelFile, uint64_t model, const AnimationClipSet& takes, AnimationClipSet& play,
                                const ReduceSettings& settings = {});
// After a converted clip was compiled: its entry in the model's compiled set is replaced (renamed to the take).
bool patchModelClip(const std::filesystem::path& modelAnim, const std::string& take, AnimationClip compiled, std::string* error = nullptr);

}  // namespace me::anim

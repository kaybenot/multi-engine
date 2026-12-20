#pragma once
// Stretching a decoded sound in time without changing its pitch (Stretch.cpp).
#include <memory>

#include "me/assets/AssetDatabase.h"
#include "me/audio/SoundFile.h"

namespace me::audio {

// The sound `factor` times as long (0.25 .. 4), same pitch; null for an empty sound.
std::shared_ptr<SoundData> stretchSound(const SoundData& in, double factor);
// The cache key of a sound stretched by `factor` (the sound's own id for 1).
AssetId stretchedKey(AssetId sound, float factor);

}  // namespace me::audio

#include "me/audio/AudioComponents.h"

#include <cstddef>

#include "me/assets/AssetDatabase.h"

namespace me {

void registerAudioComponents(ComponentRegistry& registry) {
    // Reliable: an emitter changes rarely (Audio.Play / Stop), and a missed play must not be lost.
    registry.add<AudioEmitter>(kAudioEmitterName, {
                                                      ME_FIELD_ASSET(AudioEmitter, event, Reliable, ME_ASSET_TYPE(AudioEvent)),
                                                      ME_FIELD(AudioEmitter, volume, Float, Reliable),
                                                      ME_FIELD(AudioEmitter, pitch, Float, Reliable),
                                                      ME_FIELD(AudioEmitter, flags, UInt, Reliable),
                                                      ME_FIELD(AudioEmitter, sequence, UInt, Reliable),
                                                  });
    registry.add<AudioListener>(kAudioListenerName, {ME_FIELD(AudioListener, priority, Int, None)});
}

}  // namespace me

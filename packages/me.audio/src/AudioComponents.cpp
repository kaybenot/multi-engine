#include "me/audio/AudioComponents.h"

#include <cstddef>
#include <string>
#include <vector>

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
                                                      ME_FIELD(AudioEmitter, playedAt, Float, Reliable),
                                                  });
    registry.add<AudioListener>(kAudioListenerName, {ME_FIELD(AudioListener, priority, Int, None)});
    std::vector<FieldDesc> parameters;
    for (int i = 0; i < AudioParameters::kSlots; ++i)
        parameters.push_back({"name" + std::to_string(i), static_cast<uint32_t>(offsetof(AudioParameters, name0) + i * 4), 4, FieldKind::UInt,
                              SyncMode::Reliable});
    for (int i = 0; i < AudioParameters::kSlots; ++i)
        parameters.push_back({"value" + std::to_string(i), static_cast<uint32_t>(offsetof(AudioParameters, value0) + i * 4), 4,
                              FieldKind::Float, SyncMode::Unreliable});
    registry.add<AudioParameters>(kAudioParametersName, std::move(parameters));
    registry.add<AcousticGeometry>(kAcousticGeometryName, {
                                                              ME_FIELD(AcousticGeometry, size, Vec3, Reliable),
                                                              ME_FIELD(AcousticGeometry, material, UInt, Reliable),
                                                              ME_FIELD(AcousticGeometry, center, Vec3, Reliable),
                                                              ME_FIELD(AcousticGeometry, shape, UInt, Reliable),
                                                              ME_FIELD_ASSET(AcousticGeometry, mesh, Reliable, ME_ASSET_TYPE(Model)),
                                                          });
    registry.add<AcousticProbes>(kAcousticProbesName, {
                                                          ME_FIELD(AcousticProbes, size, Vec3, Reliable),
                                                          ME_FIELD(AcousticProbes, spacing, Float, Reliable),
                                                          ME_FIELD(AcousticProbes, center, Vec3, Reliable),
                                                          ME_FIELD(AcousticProbes, height, Float, Reliable),
                                                          ME_FIELD(AcousticProbes, flags, UInt, Reliable),
                                                          ME_FIELD(AcousticProbes, pathRange, Float, Reliable),
                                                          ME_FIELD_ASSET(AcousticProbes, data, Reliable, 0),
                                                          ME_FIELD(AcousticProbes, tileSize, Float, Reliable),
                                                          ME_FIELD(AcousticProbes, tileOverlap, Float, Reliable),
                                                          ME_FIELD(AcousticProbes, loadDistance, Float, Reliable),
                                                      });
    registry.add<AcousticProbe>(kAcousticProbeName, {ME_FIELD(AcousticProbe, radius, Float, None)});
    // a volume reaches far beyond its center: clients know it wherever they are, streaming maps keep it out of cells
    registry.setAlwaysRelevant(kAcousticProbesName);
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kAudioEmitterName, "Audio");
    registry.setCategory(kAudioListenerName, "Audio");
    registry.setCategory(kAudioParametersName, "Audio");
    registry.setCategory(kAcousticGeometryName, "Audio");
    registry.setCategory(kAcousticProbesName, "Audio");
    registry.setCategory(kAcousticProbeName, "Audio");
}

}  // namespace me

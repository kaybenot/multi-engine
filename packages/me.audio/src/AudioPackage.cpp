// Package me.audio: the audio components (all processes, so they replicate) and, on clients, the
// system that plays them. The audio engine itself starts with the first sound.
#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioSystem.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

namespace me {

namespace {

class AudioPackage final : public Package, public NetcodeHooks {
public:
    // The device closes with the package (switched off, project closed): never at process exit.
    ~AudioPackage() override { audio::AudioEngine::instance().shutdown(); }

    void registerComponents(ComponentRegistry& registry) override { registerAudioComponents(registry); }

    // Clients play; the server only keeps and replicates AudioEmitter components.
    void onClientCreated(ClientHost& client) override { client.addSystem(std::make_unique<audio::AudioSystem>(client)); }
    // The server stamps emitters with the time they were played at (for clients that come later).
    void onInstanceCreated(MapInstance& instance) override { instance.addSystem(std::make_unique<audio::AudioEmitterClock>(instance)); }
};

}  // namespace

std::unique_ptr<Package> createAudioPackage() { return std::make_unique<AudioPackage>(); }

}  // namespace me

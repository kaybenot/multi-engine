// Package me.audio: the audio components (all processes, so they replicate) and, on clients, the
// system that plays them. The audio engine itself starts with the first sound.
#include "me/runtime/FrameHooks.h"
#include "me/audio/AudioComponents.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioSystem.h"
#include "me/packages/Package.h"
#include "me/runtime/WorldHost.h"

namespace me {

namespace {

class AudioPackage final : public Package, public WorldHooks, public FrameHooks {
public:
    // The device closes with the package (switched off, project closed): never at process exit.
    ~AudioPackage() override {
        audio::AudioEngine::instance().setFrameDriven(false);
        audio::AudioEngine::instance().shutdown();
    }

    // Once per frame of the process (me/render/ClientFrame.h), after the audio system of every client world set
    // its listener and emitters: 3D positions go to the spatializer once, however many clients are played.
    void onFrameUpdated(float /*dt*/) override {
        audio::AudioEngine& engine = audio::AudioEngine::instance();
        engine.setFrameDriven(true);
        engine.update();
    }

    void registerComponents(ComponentRegistry& registry) override { registerAudioComponents(registry); }

    // Clients play; the server only keeps and replicates AudioEmitter components.
    void onClientWorldCreated(WorldHost& client) override { client.addHostSystem(std::make_unique<audio::AudioSystem>(client)); }
    // The server stamps emitters with the time they were played at (for clients that come later).
    void onServerWorldCreated(WorldHost& instance) override { instance.addHostSystem(std::make_unique<audio::AudioEmitterClock>(instance)); }
};

}  // namespace

std::unique_ptr<Package> createAudioPackage() { return std::make_unique<AudioPackage>(); }

}  // namespace me

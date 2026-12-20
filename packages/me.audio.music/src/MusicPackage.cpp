// Package me.audio.music: registers its instruments with me.audio's plugin registry while it is loaded.
#include "me/audio/music/Instruments.h"
#include "me/packages/Package.h"

namespace me {

namespace {

class MusicPackage final : public Package {
public:
    MusicPackage() {
        audio::registerPlugin({&audio::synthInfo(), &audio::makeSynth});
        audio::registerPlugin({&audio::samplerInfo(), &audio::makeSampler});
    }
    ~MusicPackage() override {
        audio::unregisterPlugin("me.synth");
        audio::unregisterPlugin("me.sampler");
    }
};

}  // namespace

std::unique_ptr<Package> createMusicPackage() { return std::make_unique<MusicPackage>(); }

}  // namespace me

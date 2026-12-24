#pragma once
// An instrument that sounds as long as a window wants to play it (AudioEngine::note): a silent, endless instance of an
// event with one instrument track, whose keys the on-screen keyboard presses.
#include <memory>
#include <string>
#include <vector>

#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"

namespace me::editor::audioui {

class LiveKeys {
public:
    ~LiveKeys() { stop(); }
    // What plays: a track of an event with its instrument, its effects and the event's (`clip`: a note clip whose own
    // effects it goes through). Call it every frame the keyboard is shown; it starts again only when something changed.
    void use(const audio::AudioEventDesc& event, int track, int clip = -1);
    // An instrument alone.
    void use(const audio::EffectElement& instrument);
    void press(int key, int velocity);  // velocity 0: let go
    void tap(int key, int velocity, double seconds = 0.35);  // pressed, and let go by itself
    void update();                      // every frame
    void stop();
    bool running() const { return id_ && audio::AudioEngine::instance().playing(id_); }

private:
    void play(std::shared_ptr<audio::AudioEventDesc> desc, int strip, const std::string& same);
    audio::InstanceId id_ = 0;
    int strip_ = 0;
    std::string same_;   // what it was started with: another track or instrument starts it again
    nlohmann::json now_;
    struct Tap {
        int key;
        double until;
    };
    std::vector<Tap> taps_;
};

}  // namespace me::editor::audioui

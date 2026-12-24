#include "LiveKeys.h"

#include <algorithm>

#include <imgui.h>

namespace me::editor::audioui {

using namespace me::audio;

namespace {

constexpr float kEndless = 36000.0f;  // seconds

void onlyKeys(AudioEventDesc& d) {
    d.loopRegion = false;
    d.sections.clear();
    d.markers.clear();
    d.transitions.clear();
    d.spatial = false;
    d.stream = false;
    d.volumeRandomDb = d.pitchRandomSemitones = 0.0f;
    d.fadeIn = d.fadeOut = 0.0f;
    d.cooldown = 0.0f;
    d.maxInstances = 0;
    d.files.clear();
    d.patterns = {AudioPattern{"keys", "", 4.0f, {}}};
}

}  // namespace

void LiveKeys::use(const AudioEventDesc& event, int track, int clip) {
    if (track < 0 || track >= static_cast<int>(event.tracks.size()) || !event.tracks[static_cast<size_t>(track)].isInstrument()) return stop();
    auto d = std::make_shared<AudioEventDesc>(event);
    AudioTrack t = event.tracks[static_cast<size_t>(track)];
    AudioClip keys;
    keys.id = "keys";
    if (clip >= 0 && clip < static_cast<int>(t.clips.size())) keys.id = t.clips[static_cast<size_t>(clip)].id, keys.chain = t.clips[static_cast<size_t>(clip)].chain;
    keys.pattern = "keys";
    keys.length = kEndless;
    t.clips = {keys};
    t.mute = false;
    t.frozen = false;
    t.automation.clear();
    t.layer = {};
    d->tracks = {t};
    onlyKeys(*d);
    // (LFOs run on; what follows the timeline stands still at its start)
    std::erase_if(d->modulations, [](const Modulation& m) { return m.source == ModSource::Follower; });
    play(std::move(d), keys.chain.empty() ? 0 : 1, t.id + "/" + t.instrument.plugin + "/" + keys.id);
}

void LiveKeys::use(const EffectElement& instrument) {
    auto d = std::make_shared<AudioEventDesc>();
    AudioTrack t;
    t.id = "t1";
    t.instrument = instrument;
    AudioClip keys;
    keys.id = "keys";
    keys.pattern = "keys";
    keys.length = kEndless;
    t.clips = {keys};
    d->tracks = {t};
    onlyKeys(*d);
    play(std::move(d), 0, instrument.plugin);
}

void LiveKeys::play(std::shared_ptr<AudioEventDesc> desc, int strip, const std::string& same) {
    AudioEngine& engine = AudioEngine::instance();
    nlohmann::json now = desc->toJson();
    if (id_ && !engine.playing(id_)) id_ = 0;
    if (id_ && same == same_ && strip == strip_) {
        if (now != now_) engine.updateEvent(id_, desc), now_ = std::move(now);
        return;
    }
    stop();
    PlayParams p;
    p.owner = this;
    id_ = engine.play(0, std::move(desc), p);
    strip_ = strip;
    same_ = same;
    now_ = std::move(now);
}

void LiveKeys::press(int key, int velocity) {
    if (id_) AudioEngine::instance().note(id_, strip_, key, velocity);
}

void LiveKeys::tap(int key, int velocity, double seconds) {
    std::erase_if(taps_, [&](const Tap& t) { return t.key == key; });
    press(key, velocity);
    taps_.push_back({key, ImGui::GetTime() + seconds});
}

void LiveKeys::update() {
    const double now = ImGui::GetTime();
    std::erase_if(taps_, [&](const Tap& t) {
        if (t.until > now) return false;
        press(t.key, 0);
        return true;
    });
}

void LiveKeys::stop() {
    if (id_) AudioEngine::instance().stop(id_, true);
    id_ = 0;
    taps_.clear();
}

}  // namespace me::editor::audioui

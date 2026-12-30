#include "me/runtime/LoadingScreen.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "me/core/Log.h"

namespace me {

namespace {
// The parts of the bar a change of map gives its stages, and what the last look at the camera's surroundings gets.
constexpr float kStageWeights[] = {3.0f, 1.0f, 4.0f, 1.0f, 2.0f};
constexpr const char* kStageNames[] = {"Map files", "Map", "Models", "World", "Shaders"};
constexpr float kSettleWeight = 1.0f;
constexpr double kNameHoldsAfter = 30.0;  // s: a hold of the game that takes longer looks like a frozen game
static_assert(std::size(kStageWeights) == static_cast<size_t>(LoadingStage::Count) && std::size(kStageNames) == std::size(kStageWeights));
}  // namespace

LoadingScreen::Hold* LoadingScreen::find(uint64_t hold) {
    const auto it = std::find_if(holds_.begin(), holds_.end(), [&](const Hold& h) { return h.id == hold; });
    return it == holds_.end() ? nullptr : &*it;
}

bool LoadingScreen::holds(uint64_t hold) const { return const_cast<LoadingScreen*>(this)->find(hold) != nullptr; }

bool LoadingScreen::heldBy(Owner owner) const {
    if (owner == Owner::Engine && mapping_ && !stagesDone()) return true;
    return std::any_of(holds_.begin(), holds_.end(), [&](const Hold& h) { return h.owner == owner; });
}

bool LoadingScreen::stagesDone() const {
    return std::all_of(stages_.begin(), stages_.end(), [](float p) { return p >= 1.0f; });
}

// The screen comes up (or stays up): somebody waits.
void LoadingScreen::rise(bool atOnce) {
    if (phase_ == Phase::Hidden || phase_ == Phase::FadingOut) {
        // a new wait: also when the last screen is still fading, its bar was full
        progress_ = eased_ = 0.0f;
        if (phase_ == Phase::Hidden) upSince_ = time_;
        doneWeight_ = 0.0f;
        step_.clear();
        drawn_ = false;
        cut_ = false;
        if (phase_ == Phase::Hidden) alpha_ = 0.0f;
    }
    phase_ = Phase::Up;
    if (atOnce || settings_.fadeIn <= 0.0f) alpha_ = 1.0f;
}

uint64_t LoadingScreen::hold(Owner owner, std::string text) {
    Hold h;
    h.id = nextId_++;
    h.owner = owner;
    h.text = std::move(text);
    h.since = time_;
    holds_.push_back(std::move(h));
    if (phase_ == Phase::FadingOut) {  // the change of map before it is over: not a part of this wait's bar
        mapping_ = false;
        map_.clear();
    }
    rise(false);
    measure();
    return holds_.back().id;
}

void LoadingScreen::setProgress(uint64_t hold, float progress) {
    Hold* h = find(hold);
    if (!h || !std::isfinite(progress)) return;
    h->progress = std::max(h->progress, std::clamp(progress, 0.0f, 1.0f));
    measure();
}

void LoadingScreen::setText(uint64_t hold, std::string text) {
    Hold* h = find(hold);
    if (!h) return;
    h->text = std::move(text);
    measure();
}

void LoadingScreen::release(uint64_t hold) {
    const Hold* h = find(hold);
    if (!h) return;
    if (h->progress >= 0.0f) doneWeight_ += 1.0f;
    holds_.erase(holds_.begin() + (h - holds_.data()));
    measure();
}

void LoadingScreen::releaseAll(Owner owner) {
    std::erase_if(holds_, [&](const Hold& h) { return h.owner == owner; });
    measure();
}

void LoadingScreen::beginMap(const std::string& map) {
    if (mapping_ && map == map_ && !stagesDone()) {
        stages_[static_cast<size_t>(LoadingStage::View)] = 0.0f;  // another instance of it: another first view
        rise(true);
        return;
    }
    if (map != map_) mapDocument_ = 0;
    mapping_ = true;
    map_ = map;
    mapSince_ = time_;
    late_ = false;
    stages_.fill(0.0f);
    rise(true);
    measure();
}

void LoadingScreen::stage(LoadingStage stage, float progress) {
    if (!mapping_ || !std::isfinite(progress)) return;
    float& at = stages_[static_cast<size_t>(stage)];
    at = std::max(at, std::clamp(progress, 0.0f, 1.0f));
    measure();
}

void LoadingScreen::cancelMap() {
    if (!mapping_) return;
    stages_.fill(1.0f);
    measure();
}

void LoadingScreen::viewWaits(size_t things, const std::function<std::string()>& missing) {
    if (phase_ != Phase::Settling) return;
    viewThings_ = things;
    viewMost_ = std::max(viewMost_, things);
    quietViews_ = things == 0 ? quietViews_ + 1 : 0;
    if (things > 0 && settings_.longestWait > 0.0f && time_ - settlingSince_ > settings_.longestWait) {
        logWarn("loading screen: still {} asset(s) on their way after {:.0f} s, the game goes on{}", things, settings_.longestWait,
                missing ? ": " + missing() : std::string());
        quietViews_ = 2;
    }
    measure();
}

// What the bar and the text say now.
void LoadingScreen::measure() {
    if (!covers()) return;
    float total = doneWeight_, done = doneWeight_;
    const Hold* current = nullptr;
    for (const Hold& h : holds_) {
        if (h.progress >= 0.0f) {
            total += 1.0f;
            done += h.progress;
        }
        if (!h.text.empty() || !current) current = &h;  // the newest one that says something
    }
    busy_ = false;
    int stage = -1;
    if (mapping_)
        for (size_t i = 0; i < stages_.size(); ++i) {
            total += kStageWeights[i];
            done += kStageWeights[i] * stages_[i];
            if (stage < 0 && stages_[i] < 1.0f) stage = static_cast<int>(i);
        }
    if (presented()) {
        total += kSettleWeight;
        if (phase_ == Phase::Settling && viewMost_ > 0)
            done += kSettleWeight * (1.0f - static_cast<float>(viewThings_) / static_cast<float>(viewMost_));
    }
    if (total > 0.0f) progress_ = std::max(progress_, std::min(done / total, 1.0f));
    if (stage >= 0) {
        step_ = kStageNames[stage];
        busy_ = false;
    } else if (current) {
        if (!current->text.empty()) step_ = current->text;
        busy_ = current->progress < 0.0f;
    }
}

// A wait without an end looks like a frozen game: the log says who holds the screen.
void LoadingScreen::nameLongWaits() {
    for (Hold& h : holds_) {
        if (h.named || time_ - h.since < kNameHoldsAfter) continue;
        h.named = true;
        logWarn("loading screen: held for {:.0f} s by {} (\"{}\")", time_ - h.since,
                h.owner == Owner::Game ? "the game's code" : h.owner == Owner::Server ? "the server" : "the engine", h.text);
    }
}

void LoadingScreen::update(float dt) {
    time_ += dt;
    anyKey_ = false;
    if (presented_ > 0) --presented_;
    if (phase_ == Phase::Hidden) return;
    eased_ = std::min(eased_ + (progress_ - eased_) * (1.0f - std::exp(-10.0f * dt)) + 0.05f * dt, progress_);
    if (covers() && alpha_ < 1.0f) alpha_ = settings_.fadeIn > 0.0f ? std::min(alpha_ + dt / settings_.fadeIn, 1.0f) : 1.0f;
    nameLongWaits();
    // the server's first view and the models: the engine's own waits end some time
    if (mapping_ && !stagesDone() && settings_.longestWait > 0.0f && time_ - mapSince_ > settings_.longestWait) {
        for (const LoadingStage s : {LoadingStage::Models, LoadingStage::Shaders, LoadingStage::View}) {
            if (stages_[static_cast<size_t>(s)] >= 1.0f) continue;
            // (while the map itself is on its way there is nothing to show yet)
            if (stages_[static_cast<size_t>(LoadingStage::Files)] < 1.0f || stages_[static_cast<size_t>(LoadingStage::Scenes)] < 1.0f) continue;
            logWarn("loading screen: {} of the map {} not done after {:.0f} s, the game goes on", kStageNames[static_cast<size_t>(s)], map_,
                    settings_.longestWait);
            stage(s, 1.0f);
            late_ = true;  // the view gets no second wait
        }
    }
    const bool held = !holds_.empty() || (mapping_ && !stagesDone());
    switch (phase_) {
        case Phase::Up:
            if (held) break;
            // It never flashes: a screen that is still coming up covers the picture first.
            if (presented() && !covered()) break;
            phase_ = Phase::Settling;
            settlingSince_ = std::exchange(late_, false) ? mapSince_ : time_;
            quietViews_ = 0;
            viewThings_ = viewMost_ = 0;
            cut_ = true;
            [[fallthrough]];
        case Phase::Settling:
            if (held) {
                phase_ = Phase::Up;
                break;
            }
            // two pictures in a row: the first may only have asked for what it needs
            if (presented() && quietViews_ < 2) break;
            phase_ = Phase::FadingOut;
            progress_ = 1.0f;
            busy_ = false;
            break;  // a frame that is longer than the fade must not skip this: its map is told with the event
        case Phase::FadingOut:
            alpha_ = settings_.fadeOut > 0.0f && presented() ? std::max(alpha_ - dt / settings_.fadeOut, 0.0f) : 0.0f;
            if (alpha_ > 0.0f) break;
            phase_ = Phase::Hidden;
            mapping_ = false;
            map_.clear();
            mapDocument_ = 0;
            step_.clear();
            break;
        case Phase::Hidden: break;
    }
}

const LoadingScreen* slowestLoadingScreen(const std::vector<const LoadingScreen*>& screens) {
    const LoadingScreen* slowest = nullptr;
    for (const LoadingScreen* s : screens)
        if (s && (!slowest || s->progress() < slowest->progress())) slowest = s;
    return slowest;
}

}  // namespace me

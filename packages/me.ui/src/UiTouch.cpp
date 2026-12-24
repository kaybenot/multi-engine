#include "me/ui/UiTouch.h"

#include <algorithm>

namespace me::ui {

UiTouches::Finger* UiTouches::find(uint32_t id) {
    for (Finger& f : fingers_)
        if (f.id == id) return &f;
    return nullptr;
}

const UiTouches::Pointer* UiTouches::pointerOf(uint32_t document) const {
    for (const auto& [id, pointer] : documents_)
        if (id == document) return &pointer;
    return nullptr;
}

UiTouches::Pointer UiTouches::update(InputState& in, UiTouchTarget& target) {
    Pointer out;
    const uint32_t count = std::min(in.touchCount, static_cast<uint32_t>(InputState::kMaxTouches));
    for (Finger& f : fingers_) f.seen = false;
    documents_.clear();
    for (uint32_t i = 0; i < count; ++i) {
        const InputState::Touch& t = in.touches[i];
        Finger* f = find(t.id);
        if (!f) {
            // (one that was down before the UI looked, e.g. while a map loaded, stays the game's)
            const bool began = (t.phase & kTouchBegan) != 0;
            const UiTouchLanding landing = began ? target.land(t.id, {t.x, t.y}) : UiTouchLanding(UiTouchOwner::Game);
            // (a second finger on the same document does nothing)
            const bool first = landing.owner == UiTouchOwner::Pointer && std::none_of(fingers_.begin(), fingers_.end(), [&](const Finger& o) { return o.document == landing.document; });
            fingers_.push_back({t.id, landing.owner, false, first ? landing.document : 0});
            f = &fingers_.back();
            if (began && mouse_ == 0) mouse_ = t.id;
            // the pointer: a finger on the UI goes before one on the game, which only clicks beside everything
            const Finger* now = pointer_ != 0 ? find(pointer_) : nullptr;
            if (f->owner != UiTouchOwner::Control && (!now || (now->owner == UiTouchOwner::Game && f->owner == UiTouchOwner::Pointer))) {
                pointer_ = t.id;
                out.pressed = began;
            }
        }
        f->seen = true;
        if (f->owner != UiTouchOwner::Control) continue;
        if (t.phase & kTouchMoved) target.move(t.id, {t.x, t.y});
        if (t.phase & kTouchEnded) target.lift(t.id, {t.x, t.y}, false);
    }
    for (const Finger& f : fingers_)
        if (!f.seen && f.owner == UiTouchOwner::Control) target.lift(f.id, {}, true);
    std::erase_if(fingers_, [](const Finger& f) { return !f.seen; });
    if (!find(pointer_)) pointer_ = 0;
    if (!find(mouse_)) mouse_ = 0;

    out.touching = count > 0;
    if (const Finger* m = find(mouse_)) out.ownsMouse = m->owner != UiTouchOwner::Game;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const InputState::Touch t = in.touches[i];
        const bool ended = (t.phase & kTouchEnded) != 0;
        if (t.id == pointer_) {
            out.present = true;
            out.position = {t.x, t.y};
            out.down = !ended;
            out.released = ended;
        }
        const Finger& f = *find(t.id);
        if (f.document != 0) {
            Pointer own;
            own.touching = own.present = true;
            own.position = {t.x, t.y};
            own.down = !ended;
            own.pressed = (t.phase & kTouchBegan) != 0;
            own.released = ended;
            own.shared = t.id == pointer_;
            documents_.emplace_back(f.document, own);
        }
        if (f.owner == UiTouchOwner::Game) in.touches[kept++] = t;
        if (!ended) continue;
        if (t.id == pointer_) pointer_ = 0;
        if (t.id == mouse_) mouse_ = 0;
        std::erase_if(fingers_, [&](const Finger& f) { return f.id == t.id; });
    }
    in.touchCount = kept;
    return out;
}

}  // namespace me::ui

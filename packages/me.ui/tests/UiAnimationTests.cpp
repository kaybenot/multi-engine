// UI animation tests: easing, keyframes (documents, style sheets, built-in ones), show / hide animations, actions,
// tweens from code, translate / scale in styles and hit testing through them.
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "me/testing/Check.h"
#include "me/ui/UiInstance.h"
#include "UiTestSupport.h"

using namespace me::ui;
using namespace me::ui::testing;

namespace {

void testEasing() {
    for (int e = 0; e < static_cast<int>(Easing::Count); ++e) {
        const Easing easing = static_cast<Easing>(e);
        CHECK(near(ease(easing, 0.0f), 0.0f, 1e-3f));
        CHECK(near(ease(easing, 1.0f), 1.0f, 1e-3f));
        Easing back;
        CHECK(parseEasing(easingName(easing), back) && back == easing);
    }
    CHECK(near(ease(Easing::Linear, 0.25f), 0.25f));
    CHECK(ease(Easing::In, 0.5f) < 0.5f && ease(Easing::Out, 0.5f) > 0.5f);
    float peak = 0.0f;
    for (int k = 0; k <= 100; ++k) peak = std::max(peak, ease(Easing::OutBack, k / 100.0f));
    CHECK(peak > 1.05f);  // overshoots
    for (int k = 0; k <= 100; ++k) CHECK(ease(Easing::OutBounce, k / 100.0f) <= 1.0001f);
    Easing none;
    CHECK(!parseEasing("wobble", none));
}

void testModel() {
    AnimationDesc a;
    a.name = "glow";
    a.duration = 0.5f;
    a.delay = 0.1f;
    a.easing = Easing::InOut;
    a.repeat = 0;
    a.alternate = true;
    AnimationKey k0, k1;
    k0.opacity = 0.5f;
    k0.scale = Vec2{1.0f, 1.0f};
    k1.time = 1.0f;
    k1.background = ColorValue{{}, "accent"};
    k1.translate = Vec2{4.0f, -2.0f};
    a.keys = {k0, k1};
    AnimationDesc back;
    CHECK(fromJson(toJson(a), back));
    back.name = a.name;  // the name is the key of the animations object
    CHECK(back == a);

    auto doc = parse(R"({"animations": {"wiggle": {"duration": 0.2, "easing": "outElastic", "keys": [{"t": 0, "translate": [0, 0]}, {"t": 1, "translate": [5, 0]}]}},
        "root": {"type": "Panel", "name": "Root", "showAnimation": "popIn", "hideAnimation": "fadeOut",
                 "style": {"translate": [3, 4], "scale": 2},
                 "on": {"click": [{"do": "play", "target": "Root", "animation": "wiggle"}, {"do": "stop", "target": "Root"}]}}})");
    CHECK(doc != nullptr);
    if (!doc) return;
    CHECK(doc->animations.size() == 1 && doc->animations[0].name == "wiggle" && doc->animations[0].easing == Easing::OutElastic);
    CHECK(doc->root.showAnimation == "popIn" && doc->root.hideAnimation == "fadeOut");
    CHECK(doc->root.style.normal.translate && doc->root.style.normal.translate->x == 3.0f && doc->root.style.normal.scale && doc->root.style.normal.scale->y == 2.0f);
    CHECK(doc->root.onClick.size() == 2);
    if (doc->root.onClick.size() == 2) {
        CHECK(doc->root.onClick[0].kind == ActionKind::Play && doc->root.onClick[0].value == "wiggle");
        CHECK(doc->root.onClick[1].kind == ActionKind::Stop);
    }
    DocumentDesc again;
    CHECK(fromJson(toJson(*doc), again) && again == *doc);

    for (const std::string& name : builtinAnimationNames()) CHECK(builtinAnimation(name) != nullptr && builtinAnimation(name)->name == name);
    CHECK(builtinAnimation("fadeIn") && builtinAnimation("fadeOut")->hold && !builtinAnimation("nothing"));
}

const char* kDoc = R"({"scaler": {"mode": "constant", "reference": [400, 300]},
    "animations": {
        "fadeIn": {"duration": 1, "easing": "linear", "keys": [{"t": 0, "opacity": 0}, {"t": 1, "opacity": 1}]},
        "move": {"duration": 1, "easing": "linear", "hold": true, "keys": [{"t": 0, "translate": [0, 0]}, {"t": 1, "translate": [100, 0]}]},
        "flashRed": {"duration": 1, "easing": "linear", "keys": [{"t": 0, "background": "#ff0000"}, {"t": 1, "background": "#0000ff"}]},
        "twice": {"duration": 1, "easing": "linear", "repeat": 2, "alternate": true, "keys": [{"t": 0, "opacity": 1}, {"t": 1, "opacity": 0}]},
        "gone": {"duration": 1, "easing": "linear", "hold": true, "keys": [{"t": 0, "opacity": 1}, {"t": 1, "opacity": 0}]}
    },
    "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Button", "name": "A", "text": "A", "layout": {"position": [0, 0], "size": [100, 50], "anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0]},
         "showAnimation": "fadeIn", "hideAnimation": "gone", "on": {"click": [{"do": "play", "target": "B", "animation": "move"}]}},
        {"type": "Button", "name": "B", "text": "B", "layout": {"position": [0, 100], "size": [100, 50], "anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0]},
         "style": {"background": "#00ff00"}},
        {"type": "Button", "name": "C", "text": "C", "layout": {"position": [200, 100], "size": [100, 50], "anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0]},
         "style": {"scale": [2, 2], "translate": [0, 50]}}
    ]}})";

void testPlaying() {
    TestResources res;
    auto doc = parse(kDoc);
    CHECK(doc != nullptr);
    if (!doc) return;
    UiInstance ui;
    Recorder host;
    ui.setHost(&host);
    ui.load(doc, res);
    ui.setView(400, 300);
    ui.layout();
    const int a = ui.find("A"), b = ui.find("B"), c = ui.find("C");

    // the show animation plays when the document opens (the document's fadeIn wins over the built-in one)
    CHECK(ui.isPlaying(a, "fadeIn"));
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(a).look.opacity, 0.0f));
    ui.update(0.5f, nullptr);
    CHECK(near(ui.node(a).look.opacity, 0.5f));
    ui.update(0.6f, nullptr);
    CHECK(!ui.isPlaying(a) && near(ui.node(a).look.opacity, 1.0f));  // ended: as before

    // an action plays one on another element; "hold" keeps its last key
    clickOn(ui, "A");
    CHECK(ui.isPlaying(b, "move"));
    ui.update(0.25f, nullptr);
    CHECK(near(ui.node(b).look.translate.x, 25.0f));
    ui.update(1.0f, nullptr);
    CHECK(!ui.isPlaying(b, "move") && near(ui.node(b).look.translate.x, 100.0f));
    ui.update(1.0f, nullptr);
    CHECK(near(ui.node(b).look.translate.x, 100.0f));
    // hit testing follows what is drawn: B is now at x 100..200
    ui.layout();
    CHECK(ui.hitTest({130.0f, 125.0f}) == b);
    CHECK(ui.hitTest({50.0f, 125.0f}) != b);
    ui.stop(b, "move");
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(b).look.translate.x, 0.0f) && ui.hitTest({50.0f, 125.0f}) == b);

    // colors replace the style's while it plays
    CHECK(ui.play(b, "flashRed"));
    ui.update(0.5f, nullptr);
    CHECK(near(ui.node(b).look.background.r, 0.5f) && near(ui.node(b).look.background.b, 0.5f) && near(ui.node(b).look.background.g, 0.0f));
    CHECK(near(ui.node(b).shown.background.g, 1.0f));  // the style itself is untouched
    ui.update(1.0f, nullptr);
    CHECK(near(ui.node(b).look.background.g, 1.0f));

    // repeat + alternate: there and back
    CHECK(ui.play(b, "twice"));
    ui.update(0.75f, nullptr);
    CHECK(near(ui.node(b).look.opacity, 0.25f));
    ui.update(0.5f, nullptr);  // 1.25: on the way back
    CHECK(near(ui.node(b).look.opacity, 0.25f));
    ui.update(1.0f, nullptr);
    CHECK(!ui.isPlaying(b) && near(ui.node(b).look.opacity, 1.0f));

    // built-in ones; unknown names
    CHECK(ui.play(b, "shake") && ui.play(b, "pulse") && !ui.play(b, "nope"));
    ui.stop(b);
    CHECK(!ui.isPlaying(b));

    // a style's scale and translate: C (200..300 x 100..150) drawn twice as big around its center, 50 lower
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(c).look.scale.x, 2.0f));
    CHECK(ui.hitTest({160.0f, 175.0f}) == c);   // inside only when scaled
    CHECK(ui.hitTest({250.0f, 110.0f}) != c);   // moved away from there
    const Vec2 local = ui.toLocal(c, {150.0f, 125.0f});
    CHECK(near(local.x, 200.0f) && near(local.y, 100.0f));

    // tweens from code
    auto tween = std::make_shared<AnimationDesc>();
    tween->name = "grow";
    tween->duration = 1.0f;
    tween->easing = Easing::Linear;
    AnimationKey k0, k1;
    k0.scale = Vec2{1.0f, 1.0f};
    k1.time = 1.0f;
    k1.scale = Vec2{3.0f, 3.0f};
    tween->keys = {k0, k1};
    ui.play(b, tween);
    ui.update(0.5f, nullptr);
    CHECK(near(ui.node(b).look.scale.x, 2.0f) && ui.isPlaying(b, "grow"));
    ui.stop(b, "grow");
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(b).look.scale.x, 1.0f));
}

void testShowHide() {
    TestResources res;
    auto doc = parse(kDoc);
    if (!doc) return;
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(400, 300);
    ui.layout();
    const int a = ui.find("A");
    ui.update(2.0f, nullptr);

    // hiding plays the hide animation: still drawn, no longer clickable or focusable, code sees it hidden
    ui.focus(a);
    ui.setVisible(a, false);
    CHECK(ui.node(a).visible && ui.node(a).hiding && !ui.wantsVisible(a));
    CHECK(ui.focused() != a);
    CHECK(ui.hitTest({50.0f, 25.0f}) != a);
    ui.update(0.5f, nullptr);
    CHECK(near(ui.node(a).look.opacity, 0.5f));
    ui.setVisible(a, false);  // again: nothing changes
    CHECK(ui.node(a).hiding);
    ui.update(0.6f, nullptr);
    CHECK(!ui.node(a).visible && !ui.node(a).hiding && !ui.isShown(a));

    // showing plays the show animation
    ui.setVisible(a, true);
    CHECK(ui.isPlaying(a, "fadeIn") && ui.wantsVisible(a));
    ui.update(0.25f, nullptr);
    CHECK(near(ui.node(a).look.opacity, 0.25f));
    ui.update(1.0f, nullptr);

    // shown again while it hides: the hide animation stops, the show animation plays
    ui.setVisible(a, false);
    ui.update(0.3f, nullptr);
    ui.setVisible(a, true);
    CHECK(!ui.node(a).hiding && ui.node(a).visible && ui.isPlaying(a, "fadeIn") && !ui.isPlaying(a, "gone"));

    // stopping a hide animation hides at once
    ui.update(2.0f, nullptr);
    ui.setVisible(a, false);
    ui.stop(a, "gone");
    CHECK(!ui.node(a).visible && !ui.node(a).hiding);

    // a hidden parent: the hide animation is skipped
    ui.setVisible(a, true);
    ui.setVisible(ui.root(), false);
    ui.setVisible(a, false);
    CHECK(!ui.node(a).visible && !ui.node(a).hiding);

    // toggle actions see an element that is hiding as hidden
    ui.setVisible(ui.root(), true);
    ui.setVisible(a, true);
    ui.update(2.0f, nullptr);
    ui.setVisible(a, false);
    ActionDesc toggle;
    toggle.kind = ActionKind::Toggle;
    toggle.target = "A";
    ui.runActions(ui.root(), {toggle});
    CHECK(ui.wantsVisible(a) && !ui.node(a).hiding);
}

}  // namespace

void runAnimationTests() {
    testEasing();
    testModel();
    testPlaying();
    testShowHide();
}

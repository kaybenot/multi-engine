// Controls on a touch screen: sticks and buttons that play input actions, held by several fingers at once, and whose
// finger is whose (the controls', the documents' pointer, the game's).
#include <string>
#include <vector>

#include "me/core/Input.h"
#include "me/testing/Check.h"
#include "me/ui/UiTouch.h"

#include "UiTestSupport.h"

using namespace me;
using namespace me::ui;
using namespace me::ui::testing;

namespace {

// A stick (0..200), a jump button (600..700) and a plain button (400..500) in an 800 x 600 view.
const char* kPad = R"({"scaler": {"mode": "constantSize"}, "root": {"type": "Panel", "name": "Root", "ignorePointer": true,
    "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
    {"type": "Joystick", "name": "Stick", "action": "Player/Move", "joystick": {"deadZone": 0.2},
     "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 400], "size": [200, 200]}},
    {"type": "Button", "name": "Jump", "action": "Jump",
     "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [600, 500], "size": [100, 100]}},
    {"type": "Button", "name": "Bag",
     "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [400, 0], "size": [100, 100]}}]}})";

void open(UiInstance& ui, TestResources& res, const char* json) {
    ui.load(parse(json), res);
    ui.setView(800, 600);
    ui.layout();
    ui.update(0.016f, nullptr);
}

Vec2 valueOf(UiInstance& ui, const char* name, const std::vector<UiInstance::ControlValue>& values) {
    for (const auto& v : values)
        if (v.node == ui.find(name)) return v.value;
    return {-9, -9};
}

void testFiles() {
    // written and read back
    auto doc = parse(R"({"root": {"type": "Joystick", "name": "S", "action": "Player/Move", "actionValue": [0, 1],
        "joystick": {"mode": "floating", "size": 180, "handleSize": 0.3, "deadZone": 0.2}}})");
    CHECK(doc && doc->root.type == ElementType::Joystick && doc->root.action == "Player/Move" && doc->root.actionValue == (Vec2{0, 1}));
    CHECK(doc->root.joystick.mode == JoystickMode::Floating && doc->root.joystick.size == 180.0f && doc->root.joystick.deadZone == 0.2f);
    DocumentDesc again;
    CHECK(fromJson(toJson(*doc), again) && again == *doc);
    // nothing of it in the file of an element that does not use it
    const std::string plain = toJson(ElementDesc::make(ElementType::Button, "B")).dump();
    CHECK(plain.find("action") == std::string::npos && plain.find("joystick") == std::string::npos);
    std::vector<std::string> warnings;
    DocumentDesc bad;
    fromJson(ojson::parse(R"({"root": {"type": "Joystick", "joystick": {"mode": "flying"}}})"), bad, &warnings);
    CHECK(warnings.size() == 1 && bad.root.joystick.mode == JoystickMode::Fixed);
}

void testStick() {
    TestResources res;
    UiInstance ui;
    open(ui, res, kPad);
    const int stick = ui.find("Stick");
    std::vector<UiInstance::ControlValue> values;
    CHECK(ui.controlAt({100, 500}) == stick && ui.controlAt({650, 550}) == ui.find("Jump"));
    CHECK(ui.controlAt({450, 50}) == -1 && ui.takesPointer({450, 50}));  // a button without an action is ordinary UI
    CHECK(ui.controlAt({300, 300}) == -1 && !ui.takesPointer({300, 300}));

    ui.holdControl(stick, 1, {100, 500});
    ui.controlValues(values);
    CHECK(values.size() == 1 && valueOf(ui, "Stick", values) == Vec2{});
    CHECK((ui.node(stick).state & kStatePressed) != 0);
    ui.moveControl(1, {110, 500});  // 0.1 of the way: inside the dead zone
    ui.controlValues(values);
    CHECK(valueOf(ui, "Stick", values) == Vec2{});
    ui.moveControl(1, {160, 500});  // 0.6 of the way: (0.6 - 0.2) / 0.8
    ui.controlValues(values);
    CHECK(near(valueOf(ui, "Stick", values).x, 0.5f) && near(valueOf(ui, "Stick", values).y, 0.0f));
    ui.moveControl(1, {100, 0});  // far past the edge, up: full, + is up, and the handle stays at the edge
    ui.controlValues(values);
    CHECK(near(valueOf(ui, "Stick", values).y, 1.0f) && near(ui.node(stick).stickHandle.y, -100.0f));
    // another finger holds the button meanwhile
    ui.holdControl(ui.find("Jump"), 2, {650, 550});
    ui.controlValues(values);
    CHECK(values.size() == 2 && valueOf(ui, "Jump", values) == (Vec2{1, 0}) && near(valueOf(ui, "Stick", values).y, 1.0f));
    ui.releaseControl(1, {100, 0});
    ui.controlValues(values);
    CHECK(values.size() == 1 && ui.node(stick).stick == Vec2{} && ui.node(stick).stickHandle == Vec2{} && !(ui.node(stick).state & kStatePressed));

    // hidden, disabled and destroyed controls let go
    ui.setVisible(ui.find("Jump"), false);
    ui.controlValues(values);
    CHECK(values.empty());
    ui.releaseControl(2, {650, 550});  // nothing left to release
    ui.holdControl(stick, 3, {150, 500});
    ui.setEnabled(stick, false);
    ui.controlValues(values);
    CHECK(values.empty() && ui.node(stick).stick == Vec2{});
    ui.setEnabled(stick, true);
    ui.holdControl(stick, 4, {150, 500});
    ui.destroy(stick);
    ui.moveControl(4, {160, 500});
    ui.controlValues(values);
    CHECK(values.empty());
}

void testFloating() {
    TestResources res;
    UiInstance ui;
    open(ui, res, R"({"scaler": {"mode": "constantSize"}, "root": {"type": "Joystick", "name": "Stick", "action": "Move",
        "joystick": {"mode": "floating", "size": 100, "deadZone": 0},
        "layout": {"anchorMin": [0, 0], "anchorMax": [0.5, 1], "size": [0, 0]}}})");
    std::vector<UiInstance::ControlValue> values;
    CHECK(ui.joystickCenter(0) == (Vec2{200, 300}) && ui.joystickRadius(0) == 50.0f);
    ui.holdControl(0, 1, {60, 500});  // the base comes to the finger
    CHECK(ui.joystickCenter(0) == (Vec2{60, 500}) && ui.node(0).stick == Vec2{});
    ui.moveControl(1, {160, 500});  // twice the radius: full, the base stays
    CHECK(near(ui.node(0).stick.x, 1.0f) && ui.joystickCenter(0) == (Vec2{60, 500}));
    ui.releaseControl(1, {160, 500});
    ui.controlValues(values);
    CHECK(ui.joystickCenter(0) == (Vec2{200, 300}));

    UiInstance follow;
    open(follow, res, R"({"scaler": {"mode": "constantSize"}, "root": {"type": "Joystick", "name": "Stick", "action": "Move",
        "joystick": {"mode": "following", "size": 100, "deadZone": 0},
        "layout": {"anchorMin": [0, 0], "anchorMax": [0.5, 1], "size": [0, 0]}}})");
    follow.holdControl(0, 1, {60, 500});
    follow.moveControl(1, {160, 500});
    CHECK(near(follow.joystickCenter(0).x, 110.0f) && near(follow.node(0).stick.x, 1.0f));
    follow.moveControl(1, {85, 500});  // back over the base: the other way at once
    CHECK(near(follow.node(0).stick.x, -0.5f));
}

void testTapAndClick() {
    TestResources res;
    UiInstance ui;
    Recorder host;
    open(ui, res, kPad);
    ui.setHost(&host);
    const int jump = ui.find("Jump");
    std::vector<UiInstance::ControlValue> values;
    // down and up within one frame: the action gets it for that frame, and it is a click
    ui.holdControl(jump, 1, {650, 550});
    ui.releaseControl(1, {650, 550});
    ui.controlValues(values);
    CHECK(values.size() == 1 && host.count("click Jump") == 1);
    ui.controlValues(values);
    CHECK(values.empty() && !(ui.node(jump).state & kStatePressed));
    // lifted beside it, or canceled: no click
    ui.holdControl(jump, 1, {650, 550});
    ui.controlValues(values);
    ui.releaseControl(1, {300, 300});
    ui.holdControl(jump, 2, {650, 550});
    ui.releaseControl(2, {650, 550}, true);
    ui.controlValues(values);
    CHECK(values.empty() && host.count("click Jump") == 1);

    // the mouse plays them too
    UiInputFrame f = at(650, 550);
    f.pressed = f.down = true;
    ui.processInput(f);
    ui.controlValues(values);
    CHECK(values.size() == 1);
    f.pressed = false;
    ui.processInput(f);
    ui.controlValues(values);
    CHECK(values.size() == 1);
    f.down = false;
    f.released = true;
    ui.processInput(f);
    ui.controlValues(values);
    CHECK(values.empty() && host.count("click Jump") == 2);
    f = at(100, 500);
    f.pressed = f.down = true;
    ui.processInput(f);
    f.pressed = false;
    f.hasPointer = false;  // dragged out of the document
    f.pointer = {900, 500};
    CHECK(ui.processInput(f).pointerCaptured);
    ui.controlValues(values);
    CHECK(near(valueOf(ui, "Stick", values).x, 1.0f));
    f.down = false;
    f.released = true;
    ui.processInput(f);
    ui.controlValues(values);
    CHECK(values.empty() && ui.node(ui.find("Stick")).stick == Vec2{});
}

// ---- whose finger is whose

struct Screen {
    UiTouches touches;
    InputState in;
    UiTouches::Pointer pointer;
    struct Target final : UiTouchTarget {
        std::vector<std::string> log;
        // x < 100: a control, x < 200: other UI, the rest the game's
        UiTouchLanding land(uint32_t f, Vec2 p) override {
            log.push_back("land " + std::to_string(f));
            if (p.x >= 1000) return {UiTouchOwner::Pointer, static_cast<uint32_t>(p.x / 1000)};  // documents 1, 2, ...
            return p.x < 100 ? UiTouchOwner::Control : p.x < 200 ? UiTouchOwner::Pointer : UiTouchOwner::Game;
        }
        void move(uint32_t f, Vec2) override { log.push_back("move " + std::to_string(f)); }
        void lift(uint32_t f, Vec2, bool canceled) override { log.push_back((canceled ? "cancel " : "lift ") + std::to_string(f)); }
    } target;
    std::vector<InputState::Touch> down;

    Screen() { in.clear(); }
    // One frame: what the collector writes, then the UI's look at it.
    void frame(std::vector<InputState::Touch> now) {
        in.touchCount = 0;
        for (const auto& t : now) in.touches[in.touchCount++] = t;
        target.log.clear();
        pointer = touches.update(in, target);
    }
};

InputState::Touch touch(uint32_t id, float x, uint32_t phase) { return {id, phase, x, 10.0f, 0.0f, 0.0f, 1.0f}; }

constexpr uint32_t kBegin = kTouchDown | kTouchBegan, kHeld = kTouchDown, kMove = kTouchDown | kTouchMoved, kEnd = kTouchEnded;

void testOwners() {
    Screen s;
    s.frame({});
    CHECK(!s.pointer.touching && !s.pointer.present);
    // a thumb on the stick: the game sees no touch and no mouse
    s.frame({touch(1, 50, kBegin)});
    CHECK(s.pointer.touching && !s.pointer.present && s.pointer.ownsMouse && s.in.touchCount == 0);
    // the other thumb on the game: its primary touch, and the documents' pointer (a click beside the UI)
    s.frame({touch(1, 60, kMove), touch(2, 500, kBegin)});
    CHECK(s.target.log == (std::vector<std::string>{"move 1", "land 2"}));
    CHECK(s.in.touchCount == 1 && s.in.touches[0].id == 2 && s.pointer.present && s.pointer.pressed && s.pointer.position.x == 500.0f);
    // it stays the game's when it drags over the UI
    s.frame({touch(1, 60, kHeld), touch(2, 150, kMove)});
    CHECK(s.in.touchCount == 1 && s.in.touches[0].id == 2 && !s.pointer.pressed && s.pointer.down);
    // a third finger on a menu's button becomes the pointer
    s.frame({touch(1, 60, kHeld), touch(2, 500, kHeld), touch(3, 150, kBegin)});
    CHECK(s.pointer.pressed && s.pointer.position.x == 150.0f && s.in.touchCount == 1);
    // the control's finger is the control's wherever it goes; the button's finger is lifted
    s.frame({touch(1, 700, kMove), touch(2, 500, kHeld), touch(3, 150, kEnd)});
    CHECK(s.pointer.released && !s.pointer.down && s.in.touchCount == 1 && s.target.log == std::vector<std::string>{"move 1"});
    s.frame({touch(1, 700, kEnd), touch(2, 500, kEnd)});
    CHECK(s.target.log == std::vector<std::string>{"lift 1"} && s.pointer.ownsMouse && !s.pointer.present);
    CHECK(s.in.touchCount == 1 && (s.in.touches[0].phase & kTouchEnded));  // the game sees its finger go
    s.frame({});
    CHECK(!s.pointer.touching && s.target.log.empty());

    // the game's finger first: the mouse is the game's, also while another one plays a control
    s.frame({touch(4, 500, kBegin)});
    CHECK(!s.pointer.ownsMouse && s.pointer.pressed);
    s.frame({touch(4, 500, kHeld), touch(5, 50, kBegin)});
    CHECK(!s.pointer.ownsMouse && s.pointer.position.x == 500.0f && s.in.touchCount == 1);
    // the screen forgets them (another client took the input): the control lets go
    s.frame({});
    CHECK(s.target.log == std::vector<std::string>{"cancel 5"});
    // a tap within one frame
    s.frame({touch(6, 50, kTouchBegan | kTouchEnded)});
    CHECK(s.target.log == (std::vector<std::string>{"land 6", "lift 6"}));
    s.frame({touch(7, 150, kTouchBegan | kTouchEnded)});
    CHECK(s.pointer.pressed && s.pointer.released && !s.pointer.down && s.in.touchCount == 0);
    // one that was already down when the UI started looking is the game's
    s.frame({touch(8, 50, kHeld)});
    CHECK(s.target.log.empty() && s.in.touchCount == 1 && !s.pointer.pressed);
}

// Two people at two in-game screens: each document has its own pointer.
void testDocumentPointers() {
    Screen s;
    s.frame({touch(1, 1100, kBegin)});
    const UiTouches::Pointer* one = s.touches.pointerOf(1);
    CHECK(one && one->pressed && one->down && one->shared && s.pointer.pressed && !s.touches.pointerOf(2));
    s.frame({touch(1, 1150, kMove), touch(2, 2100, kBegin)});
    one = s.touches.pointerOf(1);
    const UiTouches::Pointer* two = s.touches.pointerOf(2);
    CHECK(one && one->down && !one->pressed && one->position.x == 1150.0f && one->shared);
    CHECK(two && two->pressed && two->position.x == 2100.0f && !two->shared);
    CHECK(s.pointer.position.x == 1150.0f && !s.pointer.pressed && s.in.touchCount == 0);  // the others' pointer is the first finger
    // a second finger on a document does nothing; one that slides over another document stays its own's
    s.frame({touch(1, 2150, kMove), touch(2, 2100, kHeld), touch(3, 2200, kBegin)});
    CHECK(s.touches.pointerOf(1)->position.x == 2150.0f && s.touches.pointerOf(2)->position.x == 2100.0f && !s.touches.pointerOf(2)->pressed);
    // the first is lifted: the other goes on as before
    s.frame({touch(1, 1100, kEnd), touch(2, 2100, kHeld), touch(3, 2200, kHeld)});
    CHECK(s.touches.pointerOf(1)->released && !s.touches.pointerOf(1)->down && s.touches.pointerOf(2)->down && !s.touches.pointerOf(2)->released);
    s.frame({touch(2, 2100, kEnd), touch(3, 2200, kHeld)});
    CHECK(!s.touches.pointerOf(1) && s.touches.pointerOf(2)->released);
    s.frame({touch(3, 2200, kHeld)});  // (it came down second: no pointer now either)
    CHECK(!s.touches.pointerOf(2));
    s.frame({});
    // a finger on the game before: the document's finger is its pointer and the shared one
    s.frame({touch(4, 500, kBegin)});
    s.frame({touch(4, 500, kHeld), touch(5, 1100, kTouchBegan | kTouchEnded)});  // a tap within one frame
    one = s.touches.pointerOf(1);
    CHECK(one && one->pressed && one->released && !one->down && one->shared && s.pointer.position.x == 1100.0f);
}

}  // namespace

void runTouchTests() {
    testFiles();
    testStick();
    testFloating();
    testTapAndClick();
    testOwners();
    testDocumentPointers();
}

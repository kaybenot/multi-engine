#pragma once
// The component and events of package me.ui. C# mirrors them (MultiEngine.UiDocument,
// MultiEngine.UiClicked, ...) with the same names and memory layout.
#include <cstdint>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"

namespace me {

class World;

// Shows a UI document (.meui) on a client: a screen-space menu or HUD over the whole view, or a
// world-space panel at the entity (name plates, health bars). Client-side like cameras: put it on
// a ClientOnly entity (Entity > UI does), or create it from client code (Ui.Open in C#).
//
// Split screen: `camera` puts a document in that camera's part of the screen (a screen-space HUD is laid out in the
// part, a world-space plate is seen through that camera), and `player` gives its menu navigation to that local
// player's gamepad (InputState::gamepads; the keyboard navigates player 0's documents).
struct UiDocument {
    uint64_t document = 0;  // AssetId of the .meui
    uint32_t flags = 0;     // UiDocumentFlags
    int32_t order = 0;      // drawing order: higher on top (and first to get the pointer)
    uint32_t source = 0;    // the entity bindings read (Health.current ...); 0 = this entity (or the local player, see flags)
    float worldScale = 0.01f;   // world space: meters per document unit
    Vec3 worldOffset{0.0f, 2.0f, 0.0f};  // world space: from the entity's position
    float maxDistance = 50.0f;  // world space: hidden farther from the camera (0 = always)
    uint32_t camera = 0;    // the camera entity whose part of the screen it is in (0 = the whole screen; world space:
                            // the screen's camera, or with split screen every part)
    int32_t player = -1;    // the local player whose gamepad navigates it (-1 = any gamepad and the keyboard)
    // AssetId of a .rendertexture the document draws into instead of the screen (0: the screen). The document gets
    // the texture's size in pixels; a pointer reaches it on every mesh whose material shows the texture (a monitor, a
    // curved panel): see docs/design/game-ui-stage4.md.
    uint64_t targetTexture = 0;
    uint32_t renderInterval = 1;  // with a targetTexture: draws every Nth frame (1: every frame; 0: only when asked)
    uint32_t renderRequest = 0;   // with a targetTexture: a change draws it in the next frame (C#: UiDocument.RequestRender)
};
static_assert(sizeof(UiDocument) == 64);

// Whether a document draws into its targetTexture in `frame` (as cameraRenderDue for cameras): by its interval, documents
// with the same one taking turns, when its renderRequest is not the one drawn last, or when the texture has no picture
// of it yet (`fresh`).
inline bool uiDocumentRenderDue(const UiDocument& d, uint32_t entity, uint64_t frame, uint32_t seenRequest, bool fresh) {
    if (fresh || d.renderRequest != seenRequest) return true;
    if (d.renderInterval <= 1) return d.renderInterval == 1;
    return (frame + entity) % d.renderInterval == 0;
}

enum UiDocumentFlags : uint32_t {
    kUiHidden = 1u << 0,         // not drawn, takes no input (Ui.Show / Ui.Hide)
    kUiWorldSpace = 1u << 1,     // at the entity (worldOffset) instead of over the screen
    kUiConstantSize = 1u << 2,   // world space: the same size at every distance (name plates)
    kUiSourcePlayer = 1u << 3,   // bindings read the local player's entity (the one this client owns)
    kUiPassThrough = 1u << 4,    // never takes the mouse from the game (HUDs that only show)
    kUiModal = 1u << 5,          // while shown, the game gets no mouse, keyboard or gamepad (pause menus)
    kUiTouchOnly = 1u << 6,      // shown only while the player uses the touch screen (on-screen sticks and buttons)
    kUiThroughObjects = 1u << 7, // with a targetTexture: the pointer reaches it also behind walls and other objects
};

// A button was clicked (or a toggle / dropdown activated with it).
struct UiClicked {
    uint64_t asset = 0;     // the document's .meui
    int64_t tag = 0;        // Ui.SetTag of the element or the nearest ancestor (list items: the item's data)
    uint32_t document = 0;  // the entity with the UiDocument
    uint32_t element = 0;   // FNV-1a of the element's name (the generated constants), or its handle
    char name[64] = {};     // the element's name
};

// A toggle, slider, dropdown or text field changed.
struct UiValueChanged {
    uint64_t asset = 0;
    int64_t tag = 0;
    uint32_t document = 0;
    uint32_t element = 0;
    float value = 0.0f;     // slider: the value; toggle: 0 / 1; dropdown: the index; text field: its length
    int32_t index = 0;      // dropdown: the index; toggle: 0 / 1
    char name[64] = {};
};

// Enter in a text field (chat lines, names): the text's first 63 bytes (Ui.GetText has all of it).
struct UiSubmitted {
    uint64_t asset = 0;
    int64_t tag = 0;
    uint32_t document = 0;
    uint32_t element = 0;
    char name[64] = {};
    char text[64] = {};
};

// Escape / gamepad East in a document with navigation or cancel actions (back, close a menu).
struct UiCanceled {
    uint64_t asset = 0;
    uint32_t document = 0;
    uint32_t element = 0;  // the focused element, 0 = none
};

// The pointer came over an element that takes it (a control, a panel with a background, an image), or left it:
// tooltips, highlights, drop targets. UiPointerExited has the same fields.
struct UiPointerEntered {
    uint64_t asset = 0;
    int64_t tag = 0;        // Ui.SetTag of the element or the nearest ancestor
    uint32_t document = 0;
    uint32_t element = 0;
};
struct UiPointerExited : UiPointerEntered {};

// A mouse button went down on an element (0 left, 1 right, 2 middle): the start of a drag, a context menu.
struct UiPointerPressed {
    uint64_t asset = 0;
    int64_t tag = 0;
    uint32_t document = 0;
    uint32_t element = 0;
    int32_t button = 0;
    float x = 0.0f, y = 0.0f;  // the pointer, document units
};

// A mouse button went up over the document, or after it went down on it: a drop. `over`: the pointer is over
// `element` (false: outside everything of this document); `began`: the button went down on `pressedElement`.
struct UiPointerReleased {
    uint64_t asset = 0;
    int64_t tag = 0;            // of `element`
    int64_t pressedTag = 0;     // of `pressedElement`
    uint32_t document = 0;
    uint32_t element = 0;
    uint32_t pressedElement = 0;
    int32_t button = 0;
    float x = 0.0f, y = 0.0f;
    uint8_t over = 0;
    uint8_t began = 0;
};

// A link in rich text (<link=id>...</link>) was clicked: quest log entries, chat names, glossary words.
struct UiLinkClicked {
    uint64_t asset = 0;
    int64_t tag = 0;
    uint32_t document = 0;
    uint32_t element = 0;   // the text element
    char name[64] = {};     // the element's name
    char link[64] = {};     // the link's id
};

inline constexpr const char* kUiLinkClickedName = "MultiEngine.UiLinkClicked";
inline constexpr const char* kUiPointerEnteredName = "MultiEngine.UiPointerEntered";
inline constexpr const char* kUiPointerExitedName = "MultiEngine.UiPointerExited";
inline constexpr const char* kUiPointerPressedName = "MultiEngine.UiPointerPressed";
inline constexpr const char* kUiPointerReleasedName = "MultiEngine.UiPointerReleased";
inline constexpr const char* kUiDocumentName = "MultiEngine.UiDocument";
inline constexpr const char* kUiClickedName = "MultiEngine.UiClicked";
inline constexpr const char* kUiValueChangedName = "MultiEngine.UiValueChanged";
inline constexpr const char* kUiSubmittedName = "MultiEngine.UiSubmitted";
inline constexpr const char* kUiCanceledName = "MultiEngine.UiCanceled";

void registerUiComponents(ComponentRegistry& registry);

// Registers the UI's events in a world's EventBus (C# may register them again with the same layout).
struct UiEventTypes {
    int32_t clicked = -1, changed = -1, submitted = -1, canceled = -1;
    int32_t pointerEntered = -1, pointerExited = -1, pointerPressed = -1, pointerReleased = -1;
    int32_t linkClicked = -1;
};
UiEventTypes registerUiEvents(World& world);

}  // namespace me

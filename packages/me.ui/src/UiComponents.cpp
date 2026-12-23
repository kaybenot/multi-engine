#include "me/ui/UiComponents.h"

#include <cstddef>

#include "me/assets/AssetDatabase.h"
#include "me/world/World.h"

namespace me {

void registerUiComponents(ComponentRegistry& registry) {
    // Client-side only (like cameras): nothing replicates.
    registry.add<UiDocument>(kUiDocumentName, {
                                                  ME_FIELD_ASSET(UiDocument, document, None, ME_ASSET_TYPE(UiDocument)),
                                                  ME_FIELD(UiDocument, flags, UInt, None),
                                                  ME_FIELD(UiDocument, order, Int, None),
                                                  ME_FIELD(UiDocument, source, UInt, None),
                                                  ME_FIELD(UiDocument, worldScale, Float, None),
                                                  ME_FIELD(UiDocument, worldOffset, Vec3, None),
                                                  ME_FIELD(UiDocument, maxDistance, Float, None),
                                                  ME_FIELD_ENTITY(UiDocument, camera, None),
                                                  ME_FIELD(UiDocument, player, Int, None),
                                                  ME_FIELD_ASSET(UiDocument, targetTexture, None, ME_ASSET_TYPE(RenderTexture)),
                                                  ME_FIELD(UiDocument, renderInterval, UInt, None),
                                                  ME_FIELD(UiDocument, renderRequest, UInt, None),
                                              });
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kUiDocumentName, "UI");
}

// Field names as C# writes them (MultiEngine.UiClicked, ...): C# registers the same events again
// when game code handles them, and an identical description keeps the events already queued.
#define ME_UI_EVENT_FIELD(Type, member, name, kind) \
    ::me::FieldDesc { name, static_cast<uint32_t>(offsetof(Type, member)), static_cast<uint32_t>(sizeof(Type::member)), ::me::FieldKind::kind, ::me::SyncMode::None }

UiEventTypes registerUiEvents(World& world) {
    EventBus& bus = world.events();
    UiEventTypes t;
    t.clicked = bus.registerType<UiClicked>(kUiClickedName, {
                                                                ME_UI_EVENT_FIELD(UiClicked, asset, "Asset", Asset),
                                                                ME_UI_EVENT_FIELD(UiClicked, tag, "Tag", Int),
                                                                ME_UI_EVENT_FIELD(UiClicked, document, "Document", UInt),
                                                                ME_UI_EVENT_FIELD(UiClicked, element, "Element", UInt),
                                                                ME_UI_EVENT_FIELD(UiClicked, name, "Name", String),
                                                            });
    t.changed = bus.registerType<UiValueChanged>(kUiValueChangedName, {
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, asset, "Asset", Asset),
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, tag, "Tag", Int),
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, document, "Document", UInt),
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, element, "Element", UInt),
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, value, "Value", Float),
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, index, "Index", Int),
                                                                          ME_UI_EVENT_FIELD(UiValueChanged, name, "Name", String),
                                                                      });
    t.submitted = bus.registerType<UiSubmitted>(kUiSubmittedName, {
                                                                      ME_UI_EVENT_FIELD(UiSubmitted, asset, "Asset", Asset),
                                                                      ME_UI_EVENT_FIELD(UiSubmitted, tag, "Tag", Int),
                                                                      ME_UI_EVENT_FIELD(UiSubmitted, document, "Document", UInt),
                                                                      ME_UI_EVENT_FIELD(UiSubmitted, element, "Element", UInt),
                                                                      ME_UI_EVENT_FIELD(UiSubmitted, name, "Name", String),
                                                                      ME_UI_EVENT_FIELD(UiSubmitted, text, "Text", String),
                                                                  });
    t.canceled = bus.registerType<UiCanceled>(kUiCanceledName, {
                                                                   ME_UI_EVENT_FIELD(UiCanceled, asset, "Asset", Asset),
                                                                   ME_UI_EVENT_FIELD(UiCanceled, document, "Document", UInt),
                                                                   ME_UI_EVENT_FIELD(UiCanceled, element, "Element", UInt),
                                                               });
    const std::vector<FieldDesc> hover = {
        ME_UI_EVENT_FIELD(UiPointerEntered, asset, "Asset", Asset),
        ME_UI_EVENT_FIELD(UiPointerEntered, tag, "Tag", Int),
        ME_UI_EVENT_FIELD(UiPointerEntered, document, "Document", UInt),
        ME_UI_EVENT_FIELD(UiPointerEntered, element, "Element", UInt),
    };
    t.pointerEntered = bus.registerType<UiPointerEntered>(kUiPointerEnteredName, hover);
    t.pointerExited = bus.registerType<UiPointerExited>(kUiPointerExitedName, hover);
    t.pointerPressed = bus.registerType<UiPointerPressed>(kUiPointerPressedName, {
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, asset, "Asset", Asset),
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, tag, "Tag", Int),
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, document, "Document", UInt),
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, element, "Element", UInt),
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, button, "Button", Int),
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, x, "X", Float),
                                                                                     ME_UI_EVENT_FIELD(UiPointerPressed, y, "Y", Float),
                                                                                 });
    t.pointerReleased = bus.registerType<UiPointerReleased>(kUiPointerReleasedName, {
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, asset, "Asset", Asset),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, tag, "Tag", Int),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, pressedTag, "PressedTag", Int),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, document, "Document", UInt),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, element, "Element", UInt),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, pressedElement, "PressedElement", UInt),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, button, "Button", Int),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, x, "X", Float),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, y, "Y", Float),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, over, "Over", Bool),
                                                                                        ME_UI_EVENT_FIELD(UiPointerReleased, began, "Began", Bool),
                                                                                    });
    t.linkClicked = bus.registerType<UiLinkClicked>(kUiLinkClickedName, {
                                                                            ME_UI_EVENT_FIELD(UiLinkClicked, asset, "Asset", Asset),
                                                                            ME_UI_EVENT_FIELD(UiLinkClicked, tag, "Tag", Int),
                                                                            ME_UI_EVENT_FIELD(UiLinkClicked, document, "Document", UInt),
                                                                            ME_UI_EVENT_FIELD(UiLinkClicked, element, "Element", UInt),
                                                                            ME_UI_EVENT_FIELD(UiLinkClicked, name, "Name", String),
                                                                            ME_UI_EVENT_FIELD(UiLinkClicked, link, "Link", String),
                                                                        });
    return t;
}

}  // namespace me

#pragma once
// The UI of one world (package me.ui): the documents of its UiDocument components, connected to
// the game.
//
//   - documents are loaded from the project's .meui files (UiAssets, shared by every world and
//     reloaded when a file changes: edit in the UI Builder while playing);
//   - input (clients, before game code): pointer, typing, menu navigation; what the UI used is
//     taken out of the client's InputState, so a click on a button never shoots in the game;
//   - bindings read components of each document's source entity (Health.current) every frame;
//   - clicks, changes, submits and cancels become events on the world's EventBus (UiClicked,
//     UiValueChanged, UiSubmitted, UiCanceled), "emit" actions send any event type of the game,
//     and reactions run actions when events of the game happen (DamageTaken -> flash).
//
// A client world gets a UiSystem (a HostSystem, so it runs inside ClientHost::update). The
// editor's edit mode previews the edited scene's documents with a UiWorld of its own (no input,
// no events).
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/replication/HostSystem.h"
#include "me/ui/UiDebugHud.h"
#include "me/ui/UiComponents.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiSplitScreen.h"
#include "me/ui/UiSurface.h"
#include "me/ui/UiTouch.h"
#include "me/world/EventBus.h"

namespace me {
class ClientHost;
struct InputState;
}  // namespace me

namespace me::ui {

// .meui / .meuss files of the open project (or game build) by asset id, parsed once and shared: assets of
// the AssetManager (me/assets/AssetManager.h). A file that changes on disk is read again and gets a new version.
class UiAssets {
public:
    static UiAssets& instance();
    std::shared_ptr<const DocumentDesc> document(AssetId id);  // nullptr: missing or unreadable
    std::shared_ptr<const StyleSheetDesc> styleSheet(AssetId id);
    uint64_t version(AssetId id);  // changes when the file was read again (0: never loaded)
    void poll();                   // looks for changed files (AssetManager::pollChanges)
    void invalidate(AssetId id);   // reads it again on the next use (the editor saved it)
    void clear();                  // project closed
    // Warnings of the last read of a file (bad values), for the editor.
    std::vector<std::string> warnings(AssetId id) const;
    // The loaders of the package's files: the package registers them when it starts, the accessors above
    // when nobody did (tests, tools).
    static void registerLoaders();
    static void unregisterLoaders();
};

// The project's string tables (Assets/Localization/<code>.json, UiLocalization.h) in Localization: read when a
// project opens and again when a file changes (checked about once a second). The first time it picks the
// system's language unless game code chose one.
void refreshLocalization(bool force = false);

// The UiResources of a world: documents from UiAssets (recording which ones a document used, so it
// reloads when any of them changes), text and images from whoever draws (UiRender sets them).
class WorldResources final : public UiResources {
public:
    Vec2 measureText(AssetId font, float size, std::string_view text, float wrapWidth) override;
    void wrapLines(AssetId font, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out) override;
    float lineHeight(AssetId font, float size) override;
    float ascent(AssetId font, float size) override;
    bool imageSize(AssetId image, Vec2& out) override;
    std::shared_ptr<const DocumentDesc> document(AssetId id) override;
    std::shared_ptr<const StyleSheetDesc> styleSheet(AssetId id) override;

    UiResources* fonts = nullptr;         // measuring (UiRender's ImGui fonts); null: an estimate
    std::vector<AssetId>* record = nullptr;  // collects the ids asked for while a document loads
};

class UiWorld final {
public:
    struct Doc {
        EntityId entity = kInvalidEntity;
        AssetId asset = 0;
        uint64_t stamp = 0;              // versions of the files it was built from
        std::vector<AssetId> dependencies;  // the .meui, its templates and style sheets
        std::unique_ptr<UiInstance> ui;
        std::unique_ptr<UiHost> host;
        uint32_t flags = 0;
        int32_t order = 0;
        int32_t player = -1;             // UiDocument::player: whose gamepad navigates it (-1: any, and the keyboard)
        bool seen = false;
        // where it was drawn last (overlay-local view units), for pointer input
        bool drawn = false;
        Vec2 origin;
        float scale = 1.0f;
        Vec2 drawnSize;                  // document units
        UiSurface surface;               // drawn into a render texture: where the pointer reaches it (UiSurface.h)
        UiSurfaceHold hold;              // ...and the press that holds on to it
        struct TexturePicture {          // what its render texture shows (UiDocument::renderInterval)
            AssetId texture = 0;         // 0: nothing of this document yet
            Vec2 size;                   // the texture's pixels
            uint64_t stamp = 0;          // the document's version
            uint32_t request = 0;        // UiDocument::renderRequest
            uint64_t passes = 0;         // SceneRenderer::uiTexturesDrawn() when it was queued
            bool complete = false;       // every picture in it was loaded
        } picture;
        float used = 0.0f;               // seconds it still draws every frame: the pointer or the keyboard is on it
        bool closing = false;            // hidden, but its root's hide animation still plays
        bool visible() const { return ((flags & kUiHidden) == 0 || closing) && ui && ui->loaded(); }
    };

    // interactive: a client's world (input, events, reactions); false: a preview of an edited scene.
    UiWorld(World& world, ClientHost* client, bool interactive);
    ~UiWorld();
    UiWorld(const UiWorld&) = delete;
    UiWorld& operator=(const UiWorld&) = delete;

    World& world() { return world_; }
    ClientHost* client() { return client_; }
    bool interactive() const { return interactive_; }
    WorldResources& resources() { return resources_; }

    // Documents of the world's UiDocument components: created, reloaded, removed.
    void sync();
    // Before game code: the client's pointer, keys and gamepad (in view units / inputScale).
    // Takes out of `input` what the UI used.
    void processInput(InputState& input, float dt);
    // After game code: bindings, reactions, style transitions.
    void update(float dt);

    std::vector<Doc>& docs() { return docs_; }
    Doc* find(EntityId document);
    UiInstance* instance(EntityId document);
    // The entity a document's bindings read.
    EntityId sourceOf(const Doc& doc) const;
    // The pointer is over a UI element that takes it (game code can ask: Ui.PointerOverUi).
    bool pointerOverUi() const { return pointerOverUi_; }
    // The view the documents were drawn in last (UiRender), in overlay units, and how input maps to it.
    void setView(float width, float height, float inputScale) {
        viewWidth_ = width;
        viewHeight_ = height;
        inputScale_ = inputScale > 0 ? inputScale : 1.0f;
    }
    // Where a point of a document shows in the view, in the pointer's units (InputState's mouse), for tools that click an
    // element: over the screen, or on a mesh that shows its render texture. False: no camera sees that point.
    bool pointerAt(const Doc& doc, Vec2 point, float& x, float& y) const;
    // Whether something in front of an in-game screen (an object, another screen, a document over the screen) takes the
    // pointer there (pointerAt's x, y). False for documents over the screen.
    bool pointerBlocked(const Doc& doc, float x, float y) const;
    uint64_t nextFrame() { return ++frame_; }  // frames drawn (UiDocument::renderInterval counts them)
    float viewWidth() const { return viewWidth_; }
    float inputScale() const { return inputScale_; }
    float viewHeight() const { return viewHeight_; }
    // Problems worth one log line (unknown event names, missing documents), once each.
    void warnOnce(const std::string& text);

    // Values of components of an entity, for bindings ("Health.current", "Transform.position.y").
    bool componentValue(EntityId entity, std::string_view reference, Value& out);
    // The debug HUD of this client's game code (C# DebugHud), drawn over its documents.
    DebugHud& hud() { return hud_; }
    // The last clicks, changes, submits and cancels (at most 64), for tools that check what an interaction did.
    struct SignalRecord {
        uint64_t seq = 0;
        EntityId document = kInvalidEntity;
        std::string element;  // its name ("" when it has none)
        SignalKind kind = SignalKind::Click;
    };
    const std::deque<SignalRecord>& signalLog() const { return signalLog_; }
    uint64_t signalSeq() const { return signalSeq_; }

private:
    DebugHud hud_;
    friend class DocHost;
    void load(Doc& doc, const UiDocument& component);
    void subscribeReactions();
    // The document in a render texture that shows at a point of the view, nothing in front of it (null: none), and where
    // the pointer's ray meets it.
    const Doc* frontSurface(float px, float py, UiSurfaceHit& hit) const;
    // The view's point (view units) in a document's units. False: the pointer's ray meets no mesh that shows it.
    static bool toDocument(const Doc& doc, float px, float py, Vec2& local);
    static bool inDocument(const Doc& doc, float px, float py, Vec2& local);  // ...and on the document
    friend class DocTouches;
    void onEvent(int32_t type, const void* data);
    void emitSignal(Doc& doc, SignalKind kind, int node);
    void emitPointer(Doc& doc, const UiPointerEvent& event);
    void emitLink(Doc& doc, int node, const std::string& link);

    struct FieldRef {
        ComponentId component = kInvalidComponent;
        const FieldDesc* field = nullptr;
        int axis = -1;  // Vec3: 0, 1, 2
        bool valid = false;
    };
    const FieldRef& resolveReference(std::string_view reference);

    World& world_;
    ClientHost* client_;
    bool interactive_;
    WorldResources resources_;
    std::vector<Doc> docs_;
    UiEventTypes events_;
    std::unordered_map<std::string, int32_t> reactionTypes_;  // event name -> type (resolved)
    std::unordered_map<int32_t, EventBus::SubscriptionId> subscriptions_;
    std::unordered_map<std::string, FieldRef> references_;
    uint64_t referencesSchema_ = 0;
    std::vector<std::string> warned_;
    bool pointerOverUi_ = false;
    uint64_t frame_ = 0;
    float viewWidth_ = 0.0f, viewHeight_ = 0.0f, inputScale_ = 1.0f;
    UiNavigation navigation_;  // menu navigation per local player (split screen)
    UiTouches touches_;          // whose finger is whose
    struct ControlFinger {       // a finger that holds a control
        uint32_t finger = 0;
        EntityId document = kInvalidEntity;
        Vec2 position;           // view units
        UiSurfaceHold hold;      // in a render texture: the mesh it holds on to
    };
    std::vector<ControlFinger> controlFingers_;
    std::vector<UiInstance::ControlValue> controlValues_;        // (scratch)
    bool touchUsed_ = false;     // the player used the touch screen last (kUiTouchOnly)
    bool mouseRests_ = false;    // the last finger was lifted at restingMouse_: there is no pointer until the mouse moves
    Vec2 restingMouse_;
    UiPointerHold pointerHold_;  // the left button while the UI keeps it from the game
    std::deque<SignalRecord> signalLog_;
    uint64_t signalSeq_ = 0;
};

// Whether something solid stands between the camera and the place a pointer hits on an in-game screen: a model (without
// kModelPointerPasses), terrain (UiOcclusion.cpp).
bool surfaceBlocked(World& world, const ClientHost* client, const UiSurfaceHit& hit);

// The HostSystem a client world gets (package me.ui).
class UiSystem final : public HostSystem {
public:
    explicit UiSystem(ClientHost& client);
    void preUpdate(World& world, float dt) override;
    void update(World& world, float dt) override;
    UiWorld& ui() { return ui_; }

private:
    ClientHost& client_;
    UiWorld ui_;
};

}  // namespace me::ui

// Editor part of package me.ui: the UI Builder window, UI documents / style sheets in the Create
// menus and the inspector (a live preview of a document), fonts' previews, Entity > UI, the
// UiDocument component's flags, world-space markers in the scene view, and the ui_document /
// ui_status tools for AI assistants.
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

#include <nlohmann/json.hpp>

#include "UiBuilder.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/netcode/NetComponents.h"
#include "me/packages/Package.h"
#include "me/render/SceneRenderer.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/PlaySession.h"
#include "me/ui/UiComponents.h"
#include "me/ui/UiRender.h"
#include "me/ui/UiSystem.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace fs = std::filesystem;
namespace mui = ::me::ui;
using ojson = nlohmann::ordered_json;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& ext) {
    std::error_code ec;
    fs::path p = folder / (stem + ext);
    for (int i = 2; fs::exists(p, ec); ++i) p = folder / (stem + " " + std::to_string(i) + ext);
    return p;
}

mui::StyleSheetDesc starterSheet() {
    mui::StyleSheetDesc s;
    auto color = [](const char* hex) {
        mui::Color c;
        mui::parseColor(hex, c);
        return c;
    };
    auto value = [&](const char* hex) { return mui::ColorValue{color(hex), ""}; };
    auto token = [](const char* name) { return mui::ColorValue{{}, name}; };
    s.tokens = {{"accent", color("#4a90e2")}, {"text", color("#ffffff")}, {"muted", color("#aab3c0")},
                {"panel", color("#161a21e8")}, {"danger", color("#e05555")}};
    mui::StyleClass title{"title", {}};
    title.rule.normal.fontSize = 56.0f;
    title.rule.normal.color = token("text");
    mui::StyleClass subtitle{"subtitle", {}};
    subtitle.rule.normal.fontSize = 28.0f;
    subtitle.rule.normal.color = token("muted");
    mui::StyleClass primary{"primary", {}};
    primary.rule.normal.background = token("accent");
    primary.rule.hover.background = value("#6aa8f0");
    primary.rule.pressed.background = value("#3a78c2");
    mui::StyleClass panel{"panel", {}};
    panel.rule.normal.background = token("panel");
    panel.rule.normal.radius = 12.0f;
    panel.rule.normal.shadowColor = value("#00000099");
    panel.rule.normal.shadowSize = 16.0f;
    panel.rule.normal.shadowOffset = mui::Vec2{0, 6};
    mui::StyleClass danger{"danger", {}};
    danger.rule.normal.background = token("danger");
    danger.rule.normal.fillColor = token("danger");
    s.classes = {title, subtitle, primary, panel, danger};
    return s;
}

bool isUiFile(const AssetInfo& a) { return a.type == AssetType::UiDocument || a.type == AssetType::UiStyleSheet; }

class UiEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        builder_ = std::make_unique<UiBuilder>(context);
    }

    void detach() override {
        if (builder_ && builder_->dirty()) builder_->save();  // closing the project never loses an edit
        builder_.reset();
        previews_.clear();
        mui::UiAssets::instance().clear();
    }

    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::FilesChanged && builder_) builder_->onFilesChanged();
    }

    bool wantsShortcuts() const override { return builder_ && builder_->focused(); }

    // ---- files
    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::MenuItem(tr("UI Document"))) createDocument(folder);
        if (ImGui::MenuItem(tr("UI Style Sheet"))) createSheet(folder);
    }

    bool openAsset(const AssetInfo& asset) override {
        if (!isUiFile(asset)) return false;
        openBuilder(asset.path);
        return true;
    }

    void drawFileContextMenu(const AssetInfo& asset) override {
        if (asset.type == AssetType::UiDocument && ImGui::MenuItem(tr("Open in UI Builder"))) openBuilder(asset.path);
    }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type == AssetType::UiDocument) return documentInspector(info);
        if (info.type == AssetType::UiStyleSheet) return sheetInspector(info);
        if (info.type == AssetType::Font) return fontInspector(info);
        return false;
    }

    // ---- menus and windows
    void windows(std::vector<WindowEntry>& out) const override { out.push_back({"UiBuilder", tr("UI"), tr("UI Builder")}); }
    void drawMenu(Menu menu) override {
        if (menu == Menu::Entity) {
            if (ImGui::BeginMenu(tr("UI"))) {
                if (ImGui::MenuItem(tr("Screen UI (new document)"))) createUiEntity(false);
                if (ImGui::MenuItem(tr("World-space UI (name plate)"))) createUiEntity(true);
                ImGui::EndMenu();
            }
        }
    }

    void drawWindows() override {
        bool& open = context_->windowOpen("UiBuilder");
        if (open && builder_) builder_->draw(open);
    }

    // ---- the UiDocument component
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        if (c.name != kUiDocumentName) return false;
        const auto* doc = reinterpret_cast<const UiDocument*>(data);
        const bool world = doc && (doc->flags & kUiWorldSpace);
        if (f.name == "document") {
            out.label = "Document";
            out.tooltip = "The .meui to show (double-click it to edit it in the UI Builder)";
            out.assetTypes = 1u << static_cast<uint32_t>(AssetType::UiDocument);
        } else if (f.name == "flags") {
            out.kind = FieldWidget::Kind::Hidden;  // checkboxes below
        } else if (f.name == "order") {
            out.tooltip = "Drawing order: higher on top (and first to get the mouse)";
        } else if (f.name == "source") {
            out.label = "Bindings Source";
            out.tooltip = "The entity whose components bindings read (Health.current); 0 = this entity, or the local player (see below)";
        } else if (f.name == "worldScale") {
            out.kind = world ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
            out.label = "Meters Per Unit";
            out.tooltip = "World space: how big one unit of the document is (0.01: a 200-unit plate is 2 m wide)";
        } else if (f.name == "worldOffset") {
            out.kind = world ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
            out.label = "Offset";
            out.tooltip = "World space: from the entity's position (above the head: 0, 2, 0)";
        } else if (f.name == "maxDistance") {
            out.kind = world ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
            out.tooltip = "World space: hidden farther from the camera (0 = always shown)";
        } else if (f.name == "targetTexture") {
            out.label = "Target Texture";
            out.tooltip = "Draws the document into this render texture instead of the screen (in-game screens): show the texture with a "
                          "material on any mesh and the mouse reaches the document where it points at that mesh";
            out.assetTypes = 1u << static_cast<uint32_t>(AssetType::RenderTexture);
        } else if (f.name == "renderInterval") {
            out.kind = doc && doc->targetTexture ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
            out.label = "Render Interval";
            out.tooltip = "Draws into the texture every Nth frame: 1 = every frame, 0 = only when game code asks (UiDocument.RequestRender). "
                          "While the pointer is on it, it draws every frame";
        } else if (f.name == "renderRequest") {
            out.kind = FieldWidget::Kind::Hidden;  // a counter of RequestRender()
        } else if (f.name == "camera") {
            out.label = "Screen Part Of";
            out.tooltip = "Split screen: the camera whose part of the screen this document is in (a player's HUD). None: the whole screen";
        } else if (f.name == "player") {
            out.label = "Local Player";
            out.tooltip = "Split screen: the local player whose gamepad navigates this document (player 0 also with the keyboard); -1 = any";
            out.min = -1.0f;
            out.max = 3.0f;
        } else {
            return false;
        }
        return true;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name != kUiDocumentName) return false;
        auto* doc = static_cast<UiDocument*>(world.get(c.id, e));
        if (!doc) return false;
        bool changed = false;
        struct Flag {
            uint32_t bit;
            const char* label;
            const char* tooltip;
        };
        static const Flag kFlags[] = {
            {kUiHidden, TR_NOOP("Not shown"), TR_NOOP("Not shown and takes no input (Ui.Show / Ui.Hide in C#)")},
            {kUiWorldSpace, TR_NOOP("World space"), TR_NOOP("At the entity, in the 3D world (name plates, health bars), instead of over the screen")},
            {kUiConstantSize, TR_NOOP("Constant size"), TR_NOOP("World space: the same size at every distance")},
            {kUiSourcePlayer, TR_NOOP("Bind to the local player"), TR_NOOP("Bindings read the entity this client owns (the HUD of the player)")},
            {kUiPassThrough, TR_NOOP("Mouse passes through"), TR_NOOP("Never takes the mouse from the game (HUDs that only show)")},
            {kUiTouchOnly, TR_NOOP("Only for touch"), TR_NOOP("Shown while the player uses the touch screen (on-screen sticks and buttons)")},
            {kUiThroughObjects, TR_NOOP("Reached through objects"), TR_NOOP("In a render texture: the pointer reaches it also behind walls and other objects")},
            {kUiModal, TR_NOOP("Modal"), TR_NOOP("While shown the game gets no mouse, keyboard or gamepad (pause menus)")},
        };
        if (ui::beginProperties("##uiflags")) {
            for (const Flag& f : kFlags) {
                ui::propertyRow(tr(f.label), tr(f.tooltip));
                bool on = (doc->flags & f.bit) != 0;
                if (ImGui::Checkbox((std::string("##") + f.label).c_str(), &on)) {
                    doc->flags = on ? doc->flags | f.bit : doc->flags & ~f.bit;
                    changed = true;
                }
            }
            ui::endProperties();
        }
        const AssetInfo* info = doc->document ? context_->assets().find(doc->document) : nullptr;
        if (info) {
            if (ui::button(tr("Open in UI Builder"), ui::Icon::Window)) openBuilder(info->path);
        } else if (ui::button(tr("New document"), ui::Icon::Plus, tr("Creates Assets/UI/<name>.meui and shows it here"))) {
            const fs::path file = createDocument(context_->project().root / "Assets" / "UI");
            if (!file.empty()) {
                doc->document = context_->assets().ensure(file);
                changed = true;
            }
        }
        if (!world.has(world.registry().idOf(kClientOnlyName), e))
            ui::helpBox(tr("UI exists only on clients: add ClientOnly to this entity, or the server warns about an unknown component."), 1);
        return changed;
    }

    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world || view.selected == kInvalidEntity) return;
        const ComponentRegistry& reg = view.world->registry();
        const auto* doc = static_cast<const UiDocument*>(view.world->get(reg.idOf(kUiDocumentName), view.selected));
        const auto* t = static_cast<const Transform*>(view.world->get(reg.idOf(kTransformName), view.selected));
        if (!doc || !t || !(doc->flags & kUiWorldSpace)) return;
        ImVec2 base, at;
        if (!view.project(t->position, base) || !view.project(t->position + doc->worldOffset, at)) return;
        const ImU32 col = ui::accentColor();
        view.draw->AddLine(base, at, (col & 0x00FFFFFF) | 0x90000000, 1.5f);
        view.draw->AddCircleFilled(at, 5.0f, col);
        view.draw->AddText(ImVec2(at.x + 8, at.y - 8), col, tr("UI"));
    }

    // ---- tools for AI assistants
    // ui_interact: the steps of the simulated mouse / keyboard run on the client's frames; checked here every frame
    void update(float /*dt*/) override {
        for (size_t i = 0; i < interactions_.size();) {
            Interaction& it = interactions_[i];
            if (it.reply.finished() || !advance(it)) {
                interactions_.erase(interactions_.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "ui_interact",
            .title = "Use the game's UI in play mode",
            .description =
                "Uses an element of the game's UI (package me.ui) in running play mode the way a player does: through the "
                "simulated mouse and keyboard of the client in the Game view (no real mouse, no focus needed - it works in "
                "the background), so the same events, actions and bindings run as for a real click (UiClicked, "
                "UiValueChanged, UiSubmitted, 'on' actions). element: a name from ui_status (or a path 'Panel/Child'). "
                "action: click (Button, or any element), toggle (Toggle), setValue (Slider: value between its min and max, "
                "by pressing at that point), setText (InputField: its text replaced by 'text' as typed; submit = true also "
                "presses Enter), select (Dropdown: 'option' by text or index), focus (keyboard / gamepad focus), navigate "
                "(direction up / down / left / right / submit / cancel: arrow keys, Enter, Escape). Answers when done "
                "(a few frames) with the element's state afterwards and the UI events it caused. Coordinates instead of a "
                "name: play_pointer.",
            .input = ToolSchema()
                         .string("element", "Element name or path (from ui_status)")
                         .choice("action", "What to do (default click)", {"click", "toggle", "setValue", "setText", "select", "focus", "navigate"})
                         .number("value", "setValue: the slider's value")
                         .string("text", "setText: the new text")
                         .boolean("submit", "setText: press Enter afterwards (default false)")
                         .property("option", {{"description", "select: the option's text or its index (0-based)"}})
                         .choice("direction", "navigate: where", {"up", "down", "left", "right", "submit", "cancel"})
                         .integer("entity", "Only the UI document of this entity")
                         .integer("client", "Client index (default: the one in the Game view; another one is shown there first)"),
            .timeoutSeconds = 30,
            .handler = [this](const ToolArgs& args, ToolCall& call) { return startInteraction(args, call); },
        });
        tools.add({
            .name = "ui_document",
            .title = "Read / write a UI document or style sheet",
            .description =
                "Game UI (package me.ui). A .meui document is JSON: {version: 1, scaler: {mode: scaleWithScreen | constantSize, reference: [1920, 1080], "
                "match: 0..1}, styleSheets: [asset ids of .meuss], tokens: {name: '#rrggbbaa'}, classes: {name: style}, variables: {name: value}, "
                "navigation: bool (gamepad / arrows move the focus), firstFocus, onCancel: [actions], icons: {name: texture asset id} (rich text <icon=name>), "
                "animations: {name: {duration, delay, easing: linear | in | out | inOut | inBack | outBack | outBounce | outElastic, repeat (0 = forever), "
                "alternate, hold, keys: [{t: 0..1, opacity, translate: [x, y], scale: [x, y], background, color, tint, borderColor, fillColor}]}} "
                "(built in: fadeIn, fadeOut, popIn, popOut, slideIn/OutUp | Down | Left | Right, pulse, shake, blink), root: element}. An element: {type: "
                "Panel | Text | Image | Button | Toggle | Slider | ProgressBar | InputField | ScrollView | Dropdown | Template | Spacer | Chart | ListView | Joystick, "
                "name (unique: code finds it), "
                "classes: [..], layout: {anchorMin: [x, y], anchorMax, pivot, position, size: [w | 'auto', h | 'auto'], minSize, maxSize, aspect, "
                "margin: [l, t, r, b], padding, container: none | row | column | grid | wrap, gap, align: start | center | end | stretch, justify: start | "
                "center | end | spaceBetween | spaceAround, columns, cellSize, grow, alignSelf, ignoreLayout, clip}, style: {background, borderColor, "
                "borderWidth, radius, color, font (asset id), fontSize, textAlign: left | center | right, verticalAlign: top | middle | bottom, wrap, "
                "opacity, image (texture asset id), imageMode: stretch | sliced | fit | fill, slice, tint, fillColor, handleColor, shadowColor, shadowSize, "
                "shadowOffset, translate: [x, y], scale: [x, y], lineSpacing, boldFont, italicFont, transition, hover: {...}, pressed, focused, disabled, selected} (colors '#rrggbb[aa]' or '$token'), text, placeholder, "
                "password, multiline, richText (tags <b> <i> <u> <s> <color=#f00|$token> <size=32|150%> <icon=name> <link=id>, '<<' = '<'), maxLength, value, "
                "min, max, step, checked, options, scrollHorizontal, scrollVertical, template (asset id of a .meui; ListView: its row), itemSize, columns "
                "(ListView: rows from its first child, bindings read item.X / item.index / item.selected, code fills items), visible, showAnimation, "
                "hideAnimation, action (Joystick, Button: the input action it plays while held, 'Player/Jump'), actionValue: [x, y] (Button), "
                "joystick: {mode: fixed | floating | following, size (0 = the element's shorter side), handleSize: 0..1, deadZone: 0..1}, "
                "interactable, ignorePointer, mask: {shape: rounded | ellipse | polygon | image, points: [[x, y]...] (polygon, 0..1), feather: soft edge "
                "width, image: texture id, imageMode, luminance, invert}, bind: {text: 'HP {Health.current} / {Health.max}', value: 'Health.current / Health.max', visible, enabled, "
                "checked, classIf: {class: expression}}, on: {click | change | submit: [actions]}, react: [{event: 'Game.DamageTaken', where: {Entity: "
                "'$source'}, do: [actions]}], nav: {up, down, left, right}, children: [...]}. Actions: {do: emit, event, args: {field: value | $value | "
                "$tag | $document | $source | '=expression'}}, {do: show | hide | toggle | focus, target}, {do: addClass | removeClass | toggleClass | "
                "flash, target, class, seconds}, {do: setText, target, text}, {do: setVar, name, value}, {do: close}, {do: play | stop, target, "
                "animation}. Bindings read components of the UiDocument's source entity (Component.field), $variables and #Element.value. A text "
                "'@key' (also {@key} in bindings) is localized from Assets/Localization/<code>.json ({code, name, strings: {key: text}}). A .meuss: {version: 1, tokens: {...}, classes: {...}, icons, "
                "animations}; a "
                "class named like a type (Button) styles every element of it. Give `content` to write the file (created if missing, normalized), "
                "omit it to read. Returns the file, its asset id and problems (bad values, binding errors).",
            .input = ToolSchema()
                         .string("path", "The file, e.g. 'Assets/UI/MainMenu.meui' or 'Assets/UI/Theme.meuss'", true)
                         .object("content", "The whole document or style sheet as JSON (see the description); omit to read"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runDocumentTool(args); },
        });
        tools.add({
            .name = "ui_status",
            .title = "UI shown in the Game view",
            .description = "The UI documents of the world in the Game view (a client's in play mode, the edited scene otherwise): their entities, "
                           "files, flags, and every element with its type, name, rectangle (document units), visibility, text, value, checked state, "
                           "focus and hover. Use it to check a layout or what a menu shows while playing.",
            .input = ToolSchema().integer("entity", "Only the document of this entity").integer("depth", "How deep to list elements (default 12)"),
            .readOnly = true,
            .handler = [this](const ToolArgs& args, ToolCall&) { return runStatusTool(args); },
        });
    }

private:
    // ---- ui_interact
    struct Interaction {
        ToolReply reply;
        nlohmann::json args;
        std::string action, element;
        EntityId document = kInvalidEntity;
        int phase = 0;        // 0: wait for the Game view to show the client, 1: steps queued, 2: the dropdown's option
        int waitFrames = 0;
        uint64_t signalsFrom = 0;
        std::vector<std::string> notes;
        float want = 0, t = 0;  // setValue: the value asked for, where the slider was pressed (0..1)
        int corrections = 0;
    };
    std::vector<Interaction> interactions_;

    ToolResult startInteraction(const ToolArgs& args, ToolCall& call) {
        PlaySession* session = context_->playSession();
        if (!session) throw ToolError("Play mode is not running (play_start): the game's UI lives in the clients.");
        Interaction it;
        it.args = args.all();
        it.action = args.string("action", "click");
        it.element = args.string("element", "");
        if (it.action != "navigate" && it.element.empty()) throw ToolError("Give the element's name (ui_status lists them).");
        if (it.action == "navigate" && !args.has("direction")) throw ToolError("navigate needs a direction.");
        if (args.has("client")) {
            const int client = static_cast<int>(args.integer("client"));
            ClientHost* shown = context_->gameViewClient();
            if (!shown || shown != &session->client(std::clamp(client, 0, std::max(session->clientCount() - 1, 0)))) {
                if (!context_->showClientInGameView(client)) throw ToolError("No client " + std::to_string(client) + ".");
                it.notes.push_back("the Game view shows client" + std::to_string(client) + " now");
                it.waitFrames = 3;  // its UI is laid out where the Game view draws it
            }
        }
        it.reply = call.defer();
        interactions_.push_back(std::move(it));
        return ToolResult{};
    }

    struct Found {
        mui::UiWorld* world = nullptr;
        mui::UiWorld::Doc* doc = nullptr;
        int node = -1;
    };

    // The element in the UI of the client in the Game view. Throws ToolError with what is there.
    Found findElement(const Interaction& it) {
        ClientHost* client = context_->gameViewClient();
        if (!client) throw ToolError("No client is shown in the Game view.");
        auto* system = client->findSystem<mui::UiSystem>();
        if (!system) throw ToolError("This client has no game UI (package me.ui).");
        Found f;
        f.world = &system->ui();
        const int64_t onlyEntity = ToolArgs(it.args).integer("entity", 0);
        std::vector<std::string> names;
        for (auto& d : f.world->docs()) {
            if (!d.visible() || (onlyEntity && d.entity != static_cast<EntityId>(onlyEntity))) continue;
            if (it.element.empty()) {  // navigate: the document that has the keyboard focus
                if (d.ui->focused() >= 0) return {f.world, &d, d.ui->focused()};
                continue;
            }
            const int node = d.ui->find(it.element);
            if (node >= 0 && f.doc) throw ToolError("'" + it.element + "' is in more than one UI document: give entity.");
            if (node >= 0) f.doc = &d, f.node = node;
            for (size_t i = 0; i < d.ui->nodeCount() && names.size() < 40; ++i)
                if (d.ui->isAlive(static_cast<int>(i)) && !d.ui->node(static_cast<int>(i)).desc.name.empty())
                    names.push_back(d.ui->node(static_cast<int>(i)).desc.name);
        }
        if (it.element.empty() && !f.doc) return f;  // navigate without a focused element: keys still go to the UI
        if (!f.doc) throw ToolError("No element '" + it.element + "' in the UI shown now. Elements: " + nlohmann::json(names).dump());
        if (!f.doc->drawn) throw ToolError("The UI document is not drawn yet (the Game view must be open and on top: editor_focus_window Game).");
        return f;
    }

    // The middle of a node (or a point inside it, fx / fy 0..1) in the pointer's units (Game view pixels).
    static void pointOf(const Found& f, int node, float fx, float fy, float& x, float& y) {
        const mui::Rect r = f.doc->ui->node(node).rect;
        pointAt(f, {r.x + r.w * fx, r.y + r.h * fy}, x, y);
    }
    static void pointAt(const Found& f, mui::Vec2 point, float& x, float& y) {
        if (!f.world->pointerAt(*f.doc, point, x, y))
            throw ToolError("No camera sees that point of the UI document: it is drawn into a render texture and no visible mesh shows it there.");
        if (f.world->pointerBlocked(*f.doc, x, y))
            throw ToolError("Something is in front of that point of the UI document's screen, as a player would find it: move the camera or the object "
                            "(or set the document's flag 'Reached through objects').");
    }

    static void clickAt(ClientHost& host, float x, float y) {
        using Kind = ClientHost::SimulatedStep::Kind;
        host.queueSimulated({Kind::Move, x, y});
        ClientHost::SimulatedStep down{Kind::Button};
        down.code = kMouseLeft;
        down.down = true;
        host.queueSimulated(down);
        down.down = false;
        host.queueSimulated(down);
    }

    static void key(ClientHost& host, int scancode) {
        ClientHost::SimulatedStep s{ClientHost::SimulatedStep::Kind::Key};
        s.code = scancode;
        s.down = true;
        host.queueSimulated(s);
        s.down = false;
        host.queueSimulated(s);
    }

    // One frame of an interaction; false when it is over (answered).
    bool advance(Interaction& it) {
        if (it.waitFrames > 0) {
            --it.waitFrames;
            return true;
        }
        ClientHost* host = context_->gameViewClient();
        if (!context_->playSession() || !host) {
            it.reply.finish(ToolResult::error("Play mode stopped."));
            return false;
        }
        if (it.phase == 1 || it.phase == 3) {  // steps running
            if (host->simulatedStepsLeft() > 0) return true;
            if (it.phase == 1 && it.action == "select") {
                it.phase = 2;
                it.waitFrames = 1;
                return true;
            }
            // a slider's handle makes the value under the pointer a little off: pressed again nearer
            if (it.action == "setValue" && it.corrections < 2) {
                try {
                    Found f = findElement(it);
                    const auto& n = f.doc->ui->node(f.node);
                    const float span = n.desc.max - n.desc.min;
                    const float tolerance = std::max(n.desc.step * 0.5f, std::fabs(span) * 0.01f);
                    if (span != 0.0f && std::fabs(n.value - it.want) > tolerance) {
                        ++it.corrections;
                        it.t = std::clamp(it.t + (it.want - n.value) / span, 0.0f, 1.0f);
                        float x = 0, y = 0;
                        pointOf(f, f.node, it.t, 0.5f, x, y);
                        clickAt(*host, x, y);
                        return true;
                    }
                } catch (const ToolError&) {
                }
            }
            return finish(it, *host);
        }
        try {
            const ToolArgs args(it.args);
            Found f = findElement(it);
            if (it.phase == 2) {  // the dropdown is open: its option
                const mui::UiInstance& ui = *f.doc->ui;
                if (ui.openDropdown() != f.node) throw ToolError("The dropdown did not open.");
                const auto& options = ui.node(f.node).desc.options;
                const nlohmann::json& want = args.get("option");
                int index = -1;
                if (want.is_number_integer()) index = want.get<int>();
                else if (want.is_string())
                    for (size_t i = 0; i < options.size(); ++i)
                        if (options[i] == want.get<std::string>()) index = static_cast<int>(i);
                if (index < 0 || index >= static_cast<int>(options.size())) {
                    key(*host, 41);  // Escape: closed again
                    throw ToolError("No option " + want.dump() + ". Options: " + nlohmann::json(options).dump());
                }
                const mui::Rect r = ui.dropdownRect();
                const float item = ui.dropdownItemHeight();
                float x = 0, y = 0;
                pointAt(f, {r.x + r.w * 0.5f, r.y + item * (static_cast<float>(index) + 0.5f)}, x, y);
                clickAt(*host, x, y);
                it.notes.push_back("chose '" + options[static_cast<size_t>(index)] + "'");
                it.phase = 3;
                return true;
            }
            // phase 0: plan the steps
            it.signalsFrom = f.world->signalSeq();
            if (f.doc) it.document = f.doc->entity;
            if (f.node >= 0) {
                if (!f.doc->ui->isShown(f.node)) throw ToolError("'" + it.element + "' is hidden now.");
                if (!f.doc->ui->node(f.node).enabled && it.action != "focus") throw ToolError("'" + it.element + "' is disabled now.");
            }
            float x = 0, y = 0;
            if (f.node >= 0) pointOf(f, f.node, 0.5f, 0.5f, x, y);
            const std::string& a = it.action;
            if (a == "click" || a == "toggle" || a == "select") {
                clickAt(*host, x, y);
            } else if (a == "setValue") {
                const auto& d = f.doc->ui->node(f.node).desc;
                if (d.type != mui::ElementType::Slider) throw ToolError("setValue is for a Slider ('" + it.element + "' is a " + mui::elementTypeName(d.type) + ").");
                if (!args.has("value")) throw ToolError("setValue needs 'value'.");
                const float span = d.max - d.min;
                it.want = static_cast<float>(args.number("value"));
                const float t = span != 0.0f ? std::clamp((it.want - d.min) / span, 0.0f, 1.0f) : 0.0f;
                it.t = t;
                pointOf(f, f.node, t, 0.5f, x, y);
                clickAt(*host, x, y);
            } else if (a == "setText") {
                if (f.doc->ui->node(f.node).desc.type != mui::ElementType::InputField) throw ToolError("setText is for an InputField.");
                clickAt(*host, x, y);  // focus (the caret goes where the click is)
                key(*host, 77);       // End
                const size_t chars = f.doc->ui->node(f.node).text.size();
                for (size_t i = 0; i < chars; ++i) key(*host, 42);  // Backspace (a byte at a time is enough: UTF-8 is removed whole)
                ClientHost::SimulatedStep text{ClientHost::SimulatedStep::Kind::Text};
                text.text = args.string("text", "");
                host->queueSimulated(text);
                if (args.boolean("submit", false)) key(*host, 40);  // Enter
            } else if (a == "focus") {
                f.doc->ui->focus(f.node);
            } else if (a == "navigate") {
                const std::string dir = args.string("direction");
                const int code = dir == "up" ? 82 : dir == "down" ? 81 : dir == "left" ? 80 : dir == "right" ? 79 : dir == "submit" ? 40 : 41;
                key(*host, code);
            } else {
                throw ToolError("Unknown action '" + a + "'.");
            }
            it.phase = 1;
            return true;
        } catch (const ToolError& e) {
            host->queueSimulated({ClientHost::SimulatedStep::Kind::Release});
            it.reply.finish(ToolResult::error(e.what()));
            return false;
        }
    }

    bool finish(Interaction& it, ClientHost& host) {
        host.queueSimulated({ClientHost::SimulatedStep::Kind::Release});  // the player's devices again
        nlohmann::json out{{"action", it.action}};
        if (!it.element.empty()) out["element"] = it.element;
        if (auto* system = host.findSystem<mui::UiSystem>()) {
            mui::UiWorld& world = system->ui();
            if (mui::UiInstance* ui = world.instance(it.document)) {
                const int node = it.element.empty() ? ui->focused() : ui->find(it.element);
                if (node >= 0) {
                    const auto& n = ui->node(node);
                    nlohmann::json state{{"type", mui::elementTypeName(n.desc.type)}, {"visible", ui->isShown(node)}, {"enabled", n.enabled}};
                    if (!n.text.empty() || n.desc.type == mui::ElementType::InputField) state["text"] = n.text;
                    if (n.desc.type == mui::ElementType::Slider || n.desc.type == mui::ElementType::ProgressBar || n.desc.type == mui::ElementType::Dropdown)
                        state["value"] = n.value;
                    if (n.desc.type == mui::ElementType::Toggle) state["checked"] = n.checked;
                    if (ui->focused() == node) state["focused"] = true;
                    out["after"] = std::move(state);
                }
            }
            nlohmann::json signals = nlohmann::json::array();
            static const char* kinds[] = {"click", "change", "submit", "cancel"};
            for (const auto& s : world.signalLog())
                if (s.seq > it.signalsFrom)
                    signals.push_back({{"event", kinds[static_cast<int>(s.kind)]}, {"element", s.element}, {"document", s.document}});
            out["uiEvents"] = std::move(signals);  // UiClicked, UiValueChanged, UiSubmitted, UiCanceled sent to the game
        }
        if (!it.notes.empty()) out["notes"] = it.notes;
        it.reply.finish(ToolResult::json(out));
        return false;
    }

    void openBuilder(const fs::path& file) {
        context_->windowOpen("UiBuilder") = true;
        context_->focusWindow("UiBuilder");
        if (builder_) builder_->open(file);
    }

    fs::path createDocument(const fs::path& folder) {
        std::error_code ec;
        fs::create_directories(folder, ec);
        const fs::path file = uniqueFile(folder, "New UI Document", ".meui");
        mui::DocumentDesc d = mui::DocumentDesc::make();
        std::string error;
        if (!mui::writeDocument(file, d, &error)) {
            logError("{}", error);
            return {};
        }
        context_->refreshAssets();
        context_->selectFile(file);
        return file;
    }

    void createSheet(const fs::path& folder) {
        const fs::path file = uniqueFile(folder, "New UI Style Sheet", ".meuss");
        std::string error;
        if (!mui::writeStyleSheet(file, starterSheet(), &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
    }

    void createUiEntity(bool worldSpace) {
        World& world = context_->editWorld();
        const ComponentId docId = world.registry().idOf(kUiDocumentName);
        const ComponentId clientOnly = world.registry().idOf(kClientOnlyName);
        if (docId == kInvalidComponent) return;
        const EntityId e = context_->createEntity(worldSpace ? tr("Name Plate") : tr("Screen UI"));
        if (e == kInvalidEntity) return;
        if (clientOnly != kInvalidComponent) world.add(clientOnly, e);
        auto* doc = static_cast<UiDocument*>(world.add(docId, e));
        *doc = UiDocument{};
        if (worldSpace) doc->flags = kUiWorldSpace | kUiPassThrough;
        context_->markSceneChanged();
    }

    // A small live preview of a document (inspector), rebuilt when the file changes.
    struct Preview {
        std::unique_ptr<mui::UiInstance> ui;
        uint64_t version = 0;
    };

    void drawPreview(const AssetInfo& info, ImVec2 size) {
        auto desc = mui::UiAssets::instance().document(info.id);
        if (!desc) return;
        Preview& p = previews_[info.id];
        const uint64_t v = mui::UiAssets::instance().version(info.id);
        if (!p.ui || p.version != v) {
            p.ui = std::make_unique<mui::UiInstance>();
            p.ui->load(desc, previewResources_);
            p.version = v;
        }
        previewResources_.fonts = &mui::ImGuiResources::instance();
        mui::ImGuiResources::instance().setRenderer(&context_->renderer());
        const mui::Vec2 ref = desc->scaler.reference;
        const float view = std::min(size.x / std::max(1.0f, ref.x), size.y / std::max(1.0f, ref.y));
        const ImVec2 frame(ref.x * view, ref.y * view);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(frame);
        ImDrawList* d = ImGui::GetWindowDrawList();
        d->AddRectFilledMultiColor(at, ImVec2(at.x + frame.x, at.y + frame.y), ui::color(ui::Role::Stage), ui::color(ui::Role::Stage),
                                   ui::color(ui::Role::StageDeep), ui::color(ui::Role::StageDeep));
        p.ui->setView(ref.x, ref.y);
        p.ui->update(ImGui::GetIO().DeltaTime, nullptr);
        mui::DrawParams dp;
        dp.draw = d;
        dp.origin = at;
        dp.scale = view * p.ui->scale();
        dp.clip = ImVec4(at.x, at.y, at.x + frame.x, at.y + frame.y);
        mui::drawInstance(*p.ui, dp);
        d->AddRect(at, ImVec2(at.x + frame.x, at.y + frame.y), ui::color(ui::Role::TextDim));
    }

    bool documentInspector(const AssetInfo& info) {
        auto desc = mui::UiAssets::instance().document(info.id);
        if (ui::button(tr("Open in UI Builder"), ui::Icon::Window, nullptr, false, -1)) openBuilder(info.path);
        ImGui::Spacing();
        if (!desc) {
            ui::helpBox(tr("This file is not a valid UI document."), 2);
        } else {
            drawPreview(info, ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetContentRegionAvail().x * 0.75f));
            size_t count = 0;
            std::vector<const mui::ElementDesc*> stack{&desc->root};
            while (!stack.empty()) {
                const mui::ElementDesc* e = stack.back();
                stack.pop_back();
                ++count;
                for (const auto& c : e->children) stack.push_back(&c);
            }
            ImGui::TextDisabled("%s", trf("{} elements, designed at {} x {}", count, static_cast<int>(desc->scaler.reference.x),
                                          static_cast<int>(desc->scaler.reference.y))
                                          .c_str());
            ui::hint(tr("C#: UiDocuments.<file name>.Asset opens it (Ui.Open), UiDocuments.<file name>.<element> are its elements."));
        }
        for (const std::string& w : mui::UiAssets::instance().warnings(info.id)) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", w.c_str());
        return true;
    }

    bool sheetInspector(const AssetInfo& info) {
        if (ui::button(tr("Open in UI Builder"), ui::Icon::Palette, nullptr, false, -1)) openBuilder(info.path);
        auto sheet = mui::UiAssets::instance().styleSheet(info.id);
        if (!sheet) {
            ui::helpBox(tr("This file is not a valid style sheet."), 2);
            return true;
        }
        ImGui::Spacing();
        ImGui::TextDisabled("%s", tr("Color tokens"));
        for (const auto& [name, c] : sheet->tokens) {
            ImGui::ColorButton(("##" + name).c_str(), ImVec4(c.r, c.g, c.b, c.a), ImGuiColorEditFlags_AlphaPreviewHalf, ImVec2(16, 16));
            ImGui::SameLine();
            ImGui::Text("$%s  %s", name.c_str(), mui::colorToString(c).c_str());
        }
        ImGui::Spacing();
        ImGui::TextDisabled("%s", tr("Classes"));
        for (const mui::StyleClass& c : sheet->classes) ImGui::BulletText("%s", c.name.c_str());
        return true;
    }

    bool fontInspector(const AssetInfo& info) {
        ImFont* font = mui::ImGuiResources::instance().font(info.id);
        if (!font) return false;
        ImDrawList* d = ImGui::GetWindowDrawList();
        for (float size : {16.0f, 28.0f, 48.0f}) {
            const char* sample = "Zażółć gęślą jaźń 0123 AaBbCc";
            const ImVec2 at = ImGui::GetCursorScreenPos();
            d->AddText(font, size, at, ImGui::GetColorU32(ImGuiCol_Text), sample);
            ImGui::Dummy(ImVec2(font->CalcTextSizeA(size, FLT_MAX, 0.0f, sample).x, size * 1.2f));
        }
        ui::hint(tr("Use it in a style: Font (UI Builder > Style)."));
        return true;
    }

    // ---- tools
    ToolResult runDocumentTool(const ToolArgs& args) {
        fs::path path = pathFromUtf8(args.string("path"));
        if (path.is_relative()) path = context_->project().root / path;
        const AssetType type = AssetDatabase::typeFromExtension(path);
        if (type != AssetType::UiDocument && type != AssetType::UiStyleSheet) throw ToolError("the path must end in .meui (a UI document) or .meuss (a style sheet)");
        const fs::path assets = context_->project().root / "Assets";
        const fs::path rel = path.lexically_normal().lexically_relative(assets.lexically_normal());
        if (rel.empty() || *rel.begin() == "..") throw ToolError("UI files belong in Assets/ (e.g. Assets/UI/MainMenu.meui)");
        std::vector<std::string> warnings;
        std::string error;
        nlohmann::json out;
        if (args.has("content")) {
            const ojson content = ojson::parse(args.get("content").dump());
            if (type == AssetType::UiDocument) {
                mui::DocumentDesc d;
                if (!mui::fromJson(content, d, &warnings)) throw ToolError("content is not a UI document object");
                if (!mui::writeDocument(path, d, &error)) throw ToolError(error);
            } else {
                mui::StyleSheetDesc s;
                if (!mui::fromJson(content, s, &warnings)) throw ToolError("content is not a style sheet object");
                if (!mui::writeStyleSheet(path, s, &error)) throw ToolError(error);
            }
            context_->refreshAssets();
            const AssetId id = context_->assets().ensure(path);
            mui::UiAssets::instance().invalidate(id);
            if (builder_ && builder_->file() == path) builder_->onFilesChanged();
            out["written"] = true;
        }
        const AssetId id = context_->assets().ensure(path);
        out["path"] = pathToUtf8(rel);
        out["assetId"] = AssetDatabase::idToString(id);
        if (type == AssetType::UiDocument) {
            mui::DocumentDesc d;
            if (!mui::readDocument(path, d, &error, &warnings)) throw ToolError(error);
            out["content"] = nlohmann::json::parse(mui::toJson(d).dump());
            // binding and template problems, as the runtime sees them
            mui::WorldResources res;
            mui::UiInstance check;
            check.load(std::make_shared<mui::DocumentDesc>(d), res);
            for (const std::string& p : check.problems()) warnings.push_back(p);
        } else {
            mui::StyleSheetDesc s;
            if (!mui::readStyleSheet(path, s, &error)) throw ToolError(error);
            out["content"] = nlohmann::json::parse(mui::toJson(s).dump());
        }
        out["problems"] = warnings;
        return ToolResult::json(out);
    }

    ToolResult runStatusTool(const ToolArgs& args) {
        World* world = context_->viewedWorld();
        if (!world) throw ToolError("no world is shown");
        const ComponentId docId = world->registry().idOf(kUiDocumentName);
        const int64_t only = args.integer("entity", 0);
        const int maxDepth = static_cast<int>(args.integer("depth", 12));
        mui::UiWorld* live = nullptr;
        if (ClientHost* client = context_->playSession() ? context_->viewedClient() : nullptr)
            if (auto* system = client->findSystem<mui::UiSystem>()) live = &system->ui();
        nlohmann::json docs = nlohmann::json::array();
        for (EntityId e : world->entitiesWith(docId)) {
            if (only && e != static_cast<EntityId>(only)) continue;
            const auto* c = static_cast<const UiDocument*>(world->get(docId, e));
            nlohmann::json j;
            j["entity"] = e;
            const AssetInfo* info = context_->assets().find(c->document);
            j["document"] = info ? info->relative : AssetDatabase::idToString(c->document);
            j["flags"] = c->flags;
            j["order"] = c->order;
            mui::UiInstance* inst = live ? live->instance(e) : nullptr;
            std::unique_ptr<mui::UiInstance> temp;
            mui::WorldResources res;
            if (!inst) {  // edit mode: lay it out at the reference resolution
                auto desc = mui::UiAssets::instance().document(c->document);
                if (desc) {
                    temp = std::make_unique<mui::UiInstance>();
                    temp->load(desc, res);
                    temp->setView(desc->scaler.reference.x, desc->scaler.reference.y);
                    temp->update(0.0f, nullptr);
                    temp->layout();
                    inst = temp.get();
                }
            }
            if (inst && inst->root() >= 0) {
                j["size"] = {inst->size().x, inst->size().y};
                j["scale"] = inst->scale();
                std::function<nlohmann::json(int, int)> dump = [&](int i, int depth) {
                    const auto& n = inst->node(i);
                    nlohmann::json x;
                    x["type"] = mui::elementTypeName(n.desc.type);
                    if (!n.desc.name.empty()) x["name"] = n.desc.name;
                    x["rect"] = {std::round(n.rect.x), std::round(n.rect.y), std::round(n.rect.w), std::round(n.rect.h)};
                    if (!n.visible) x["visible"] = false;
                    if (!n.text.empty()) x["text"] = n.text;
                    if (n.desc.type == mui::ElementType::Slider || n.desc.type == mui::ElementType::ProgressBar || n.desc.type == mui::ElementType::Dropdown)
                        x["value"] = n.value;
                    if (n.desc.type == mui::ElementType::Toggle) x["checked"] = n.checked;
                    if (inst->focused() == i) x["focused"] = true;
                    if (inst->hovered() == i) x["hovered"] = true;
                    if (!n.classes.empty()) x["classes"] = n.classes;
                    if (n.visible && depth < maxDepth && !n.children.empty()) {
                        nlohmann::json kids = nlohmann::json::array();
                        for (int k : n.children)
                            if (inst->isAlive(k)) kids.push_back(dump(k, depth + 1));
                        x["children"] = std::move(kids);
                    }
                    return x;
                };
                j["root"] = dump(inst->root(), 0);
                if (!inst->problems().empty()) j["problems"] = inst->problems();
            }
            docs.push_back(std::move(j));
        }
        nlohmann::json out;
        out["playing"] = context_->playSession() != nullptr;
        if (live) out["pointerOverUi"] = live->pointerOverUi();
        out["documents"] = std::move(docs);
        return ToolResult::json(out);
    }

    std::unique_ptr<UiBuilder> builder_;
    std::map<AssetId, Preview> previews_;
    mui::WorldResources previewResources_;
};

}  // namespace

std::unique_ptr<EditorPackage> createUiEditor() { return std::make_unique<UiEditor>(); }

}  // namespace me::editor

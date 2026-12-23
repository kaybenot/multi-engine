// The game UI's operations for tools driving a game client started with --automation (ClientAutomation.h; the
// editor's build_client_ui tool for AI assistants, docs/design/agent-mode.md): "ui_status" lists what is shown,
// "ui_interact" uses an element through the client's simulated mouse and keyboard (ClientHost::queueSimulated), so
// the same events and actions run as for a player's click. Registered while the package is loaded; nothing runs
// unless a tool asks.
#include <algorithm>
#include <cmath>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "me/core/Input.h"
#include "me/replication/ClientAutomation.h"
#include "me/replication/ClientHost.h"
#include "me/ui/UiSystem.h"

namespace me::ui {

using nlohmann::json;

namespace {

UiWorld& uiOf(ClientHost* client) {
    if (!client) throw std::runtime_error("the client has no game yet (not connected / no session)");
    auto* system = client->findSystem<UiSystem>();
    if (!system) throw std::runtime_error("this client has no game UI");
    return system->ui();
}

// a point of a rect of the document in the pointer's units (pixels of the view)
void pointOf(const UiWorld& world, const UiWorld::Doc& doc, const Rect& r, float fx, float fy, float& x, float& y) {
    if (doc.surface.valid) {  // in a render texture: where that point shows on a mesh
        if (!surfaceToView(doc.surface, {r.x + r.w * fx, r.y + r.h * fy}, x, y))
            throw std::runtime_error("no camera sees that point of the UI document's surface");
        x *= world.inputScale();
        y *= world.inputScale();
        return;
    }
    x = (doc.origin.x + (r.x + r.w * fx) * doc.scale) * world.inputScale();
    y = (doc.origin.y + (r.y + r.h * fy) * doc.scale) * world.inputScale();
}
void pointOf(const UiWorld& world, const UiWorld::Doc& doc, int node, float fx, float fy, float& x, float& y) {
    pointOf(world, doc, doc.ui->node(node).rect, fx, fy, x, y);
}

void click(ClientHost& host, float x, float y) {
    using Kind = ClientHost::SimulatedStep::Kind;
    host.queueSimulated({Kind::Move, x, y});
    ClientHost::SimulatedStep b{Kind::Button};
    b.code = kMouseLeft;
    b.down = true;
    host.queueSimulated(b);
    b.down = false;
    host.queueSimulated(b);
}

void key(ClientHost& host, int scancode) {
    ClientHost::SimulatedStep k{ClientHost::SimulatedStep::Kind::Key};
    k.code = scancode;
    k.down = true;
    host.queueSimulated(k);
    k.down = false;
    host.queueSimulated(k);
}

json describe(UiWorld& world, const UiWorld::Doc& doc, int node) {
    const auto& n = doc.ui->node(node);
    json e{{"type", elementTypeName(n.desc.type)}};
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool seen = true;
    if (doc.surface.valid) {  // on a mesh: a corner may face away from the camera, then there is no rect to give
        const Rect r = n.rect;
        seen = surfaceToView(doc.surface, {r.x, r.y}, x0, y0) && surfaceToView(doc.surface, {r.x + r.w, r.y + r.h}, x1, y1);
    }
    if (seen) {
        pointOf(world, doc, node, 0, 0, x0, y0);
        pointOf(world, doc, node, 1, 1, x1, y1);
        e["rect"] = {std::round(x0), std::round(y0), std::round(x1 - x0), std::round(y1 - y0)};
    }
    if (!n.desc.name.empty()) e["name"] = n.desc.name;
    if (!doc.ui->isShown(node)) e["visible"] = false;
    if (!n.enabled) e["enabled"] = false;
    if (!n.text.empty()) e["text"] = n.text;
    if (n.desc.type == ElementType::Slider || n.desc.type == ElementType::ProgressBar || n.desc.type == ElementType::Dropdown) e["value"] = n.value;
    if (n.desc.type == ElementType::Toggle) e["checked"] = n.checked;
    if (doc.ui->focused() == node) e["focused"] = true;
    return e;
}

json status(ClientHost* client, const json& args) {
    UiWorld& world = uiOf(client);
    const int maxElements = std::clamp(args.value("maxElements", 300), 1, 5000);
    json docs = json::array();
    int budget = maxElements;
    for (auto& d : world.docs()) {
        if (!d.ui || !d.ui->loaded()) continue;
        json elements = json::array();
        for (size_t i = 0; i < d.ui->nodeCount() && budget > 0; ++i) {
            const int node = static_cast<int>(i);
            if (!d.ui->isAlive(node)) continue;
            elements.push_back(describe(world, d, node));
            --budget;
        }
        docs.push_back({{"entity", d.entity}, {"visible", d.visible()}, {"drawn", d.drawn}, {"elements", std::move(elements)}});
    }
    return {{"documents", std::move(docs)}, {"pointerOverUi", world.pointerOverUi()}, {"lastEvent", world.signalSeq()}};
}

json interact(ClientHost* client, const json& args) {
    UiWorld& world = uiOf(client);
    ClientHost& host = *client;
    const std::string element = args.value("element", std::string());
    const std::string action = args.value("action", std::string("click"));
    const EntityId only = static_cast<EntityId>(args.value("entity", int64_t{0}));
    UiWorld::Doc* doc = nullptr;
    int node = -1;
    for (auto& d : world.docs()) {
        if (!d.visible() || (only && d.entity != only)) continue;
        const int found = element.empty() ? d.ui->focused() : d.ui->find(element);
        if (found < 0) continue;
        if (doc) throw std::runtime_error("'" + element + "' is in more than one UI document: give entity");
        doc = &d;
        node = found;
    }
    if (action == "navigate") {
        const std::string dir = args.value("direction", std::string());
        const int code = dir == "up" ? 82 : dir == "down" ? 81 : dir == "left" ? 80 : dir == "right" ? 79 : dir == "submit" ? 40 : dir == "cancel" ? 41 : -1;
        if (code < 0) throw std::runtime_error("direction: up, down, left, right, submit or cancel");
        key(host, code);
        return {{"queued", true}};
    }
    if (!doc) throw std::runtime_error("no element '" + element + "' in the UI shown now (ui_status lists them)");
    if (!doc->drawn) throw std::runtime_error("the UI document is not drawn yet");
    if (!doc->ui->isShown(node)) throw std::runtime_error("'" + element + "' is hidden now");
    const auto& n = doc->ui->node(node);
    if (!n.enabled && action != "focus") throw std::runtime_error("'" + element + "' is disabled now");
    float x = 0, y = 0;
    pointOf(world, *doc, node, 0.5f, 0.5f, x, y);
    json out{{"queued", true}, {"lastEvent", world.signalSeq()}};
    if (action == "click" || action == "toggle") {
        click(host, x, y);
    } else if (action == "setValue") {
        if (n.desc.type != ElementType::Slider) throw std::runtime_error("setValue is for a Slider");
        const float span = n.desc.max - n.desc.min;
        const float t = span != 0.0f ? std::clamp((args.value("value", 0.0f) - n.desc.min) / span, 0.0f, 1.0f) : 0.0f;
        pointOf(world, *doc, node, t, 0.5f, x, y);
        click(host, x, y);
    } else if (action == "setText") {
        if (n.desc.type != ElementType::InputField) throw std::runtime_error("setText is for an InputField");
        click(host, x, y);
        key(host, 77);  // End
        const size_t chars = utf8Count(n.text);
        for (size_t i = 0; i < chars; ++i) key(host, 42);  // Backspace (one per character)
        ClientHost::SimulatedStep text{ClientHost::SimulatedStep::Kind::Text};
        text.text = args.value("text", std::string());
        host.queueSimulated(text);
        if (args.value("submit", false)) key(host, 40);
    } else if (action == "select") {
        if (n.desc.type != ElementType::Dropdown) throw std::runtime_error("select is for a Dropdown");
        if (doc->ui->openDropdown() != node) {  // first: open it; the caller asks again once it is open
            click(host, x, y);
            out["again"] = true;
            return out;
        }
        const auto& options = n.desc.options;
        const json& want = args.contains("option") ? args["option"] : json();
        int index = -1;
        if (want.is_number_integer()) index = want.get<int>();
        else if (want.is_string())
            for (size_t i = 0; i < options.size(); ++i)
                if (options[i] == want.get<std::string>()) index = static_cast<int>(i);
        if (index < 0 || index >= static_cast<int>(options.size())) {
            key(host, 41);  // Escape
            throw std::runtime_error("no option " + want.dump() + "; options: " + json(options).dump());
        }
        const Rect r = doc->ui->dropdownRect();
        const float item = doc->ui->dropdownItemHeight();
        pointOf(world, *doc, Rect{r.x, r.y + item * static_cast<float>(index), r.w, item}, 0.5f, 0.5f, x, y);
        click(host, x, y);
    } else if (action == "focus") {
        doc->ui->focus(node);
        out["queued"] = false;
    } else {
        throw std::runtime_error("action: click, toggle, setValue, setText, select, focus or navigate");
    }
    host.queueSimulated({ClientHost::SimulatedStep::Kind::Release});  // the player's devices again afterwards
    return out;
}

json events(ClientHost* client, const json& args) {
    UiWorld& world = uiOf(client);
    const uint64_t after = args.value("after", uint64_t{0});
    static const char* kinds[] = {"click", "change", "submit", "cancel"};
    json list = json::array();
    for (const auto& s : world.signalLog())
        if (s.seq > after) list.push_back({{"seq", s.seq}, {"event", kinds[static_cast<int>(s.kind)]}, {"element", s.element}, {"document", s.document}});
    return {{"events", std::move(list)}, {"lastEvent", world.signalSeq()}};
}

}  // namespace

void registerUiAutomation() {
    registerClientAutomation("ui_status", status);
    registerClientAutomation("ui_interact", interact);
    registerClientAutomation("ui_events", events);
}

void unregisterUiAutomation() {
    for (const char* op : {"ui_status", "ui_interact", "ui_events"}) unregisterClientAutomation(op);
}

}  // namespace me::ui

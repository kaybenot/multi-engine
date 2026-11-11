// The C functions the package's C# assembly (MultiEngine.UI) calls with [DllImport("me.ui")].
// host: the ClientHost* of the calling world (isServer == 0); the server has no UI, so its calls do
// nothing. doc: the entity with the UiDocument. id: an element (name hash or handle, 0 = the root).
#include <cstring>
#include <string>
#include <vector>

#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/ui/UiSystem.h"

using namespace me;
using namespace me::ui;

namespace {

UiWorld* worldOf(void* host, int32_t isServer) {
    if (!host || isServer) return nullptr;
    auto* system = static_cast<ClientHost*>(host)->findSystem<UiSystem>();
    return system ? &system->ui() : nullptr;
}

// The document's live elements (loaded now if the component was added this frame).
UiInstance* docOf(void* host, int32_t isServer, uint32_t doc) {
    UiWorld* w = worldOf(host, isServer);
    if (!w) return nullptr;
    UiInstance* ui = w->instance(doc);
    if (!ui) {
        w->sync();
        ui = w->instance(doc);
    }
    return ui;
}

int nodeOf(UiInstance* ui, uint32_t id) {
    if (!ui) return -1;
    if (id == 0) return ui->root();
    return ui->resolve(id);
}

}  // namespace

#define ME_UI_NODE(host, isServer, doc, id) \
    UiInstance* ui = docOf(host, isServer, doc); \
    const int node = nodeOf(ui, id)

// An element by name or path ("Inventory/Slot3/Icon"): its id (0 = none).
extern "C" ME_EXPORT uint32_t meUiFind(void* host, int32_t isServer, uint32_t doc, const char* path) {
    UiInstance* ui = docOf(host, isServer, doc);
    if (!ui || !path) return 0;
    const int i = ui->find(path);
    return i >= 0 ? ui->idOf(i) : 0;
}

// An element inside `parent` (any depth, breadth first) by name: list items made from one template
// repeat names, so their insides are found from the item.
extern "C" ME_EXPORT uint32_t meUiFindIn(void* host, int32_t isServer, uint32_t doc, uint32_t parent, const char* name) {
    ME_UI_NODE(host, isServer, doc, parent);
    if (node < 0 || !name) return 0;
    std::vector<int> queue = ui->node(node).children;
    for (size_t i = 0; i < queue.size(); ++i) {
        const int k = queue[i];
        if (!ui->isAlive(k)) continue;
        if (ui->node(k).desc.name == name) return ui->idOf(k);
        queue.insert(queue.end(), ui->node(k).children.begin(), ui->node(k).children.end());
    }
    return 0;
}

extern "C" ME_EXPORT int32_t meUiExists(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 ? 1 : 0;
}

// 1 when the document is loaded (its .meui was found).
extern "C" ME_EXPORT int32_t meUiLoaded(void* host, int32_t isServer, uint32_t doc) { return docOf(host, isServer, doc) ? 1 : 0; }

extern "C" ME_EXPORT void meUiSetText(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* text) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setText(node, text ? text : "");
}

// Copies the text (zero terminated, cut to capacity) and returns its full length in bytes.
extern "C" ME_EXPORT int32_t meUiGetText(void* host, int32_t isServer, uint32_t doc, uint32_t id, char* buffer, int32_t capacity) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0) return 0;
    const std::string& t = ui->node(node).text;
    if (buffer && capacity > 0) {
        const size_t n = std::min(t.size(), static_cast<size_t>(capacity - 1));
        std::memcpy(buffer, t.data(), n);
        buffer[n] = 0;
    }
    return static_cast<int32_t>(t.size());
}

extern "C" ME_EXPORT void meUiSetValue(void* host, int32_t isServer, uint32_t doc, uint32_t id, float value, int32_t notify) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setValue(node, value, notify != 0);
}

extern "C" ME_EXPORT float meUiGetValue(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 ? ui->node(node).value : 0.0f;
}

extern "C" ME_EXPORT void meUiSetChecked(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t checked, int32_t notify) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setChecked(node, checked != 0, notify != 0);
}

extern "C" ME_EXPORT int32_t meUiGetChecked(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 && ui->node(node).checked ? 1 : 0;
}

extern "C" ME_EXPORT void meUiSetVisible(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t visible) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setVisible(node, visible != 0);
}

// 1 when the element and every ancestor are visible.
extern "C" ME_EXPORT int32_t meUiIsVisible(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 && ui->isShown(node) ? 1 : 0;
}

extern "C" ME_EXPORT void meUiSetEnabled(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t enabled) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setEnabled(node, enabled != 0);
}

extern "C" ME_EXPORT int32_t meUiIsEnabled(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 && ui->node(node).enabled ? 1 : 0;
}

// op: 0 add, 1 remove, 2 toggle; returns whether it has the class afterwards.
extern "C" ME_EXPORT int32_t meUiClass(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* cls, int32_t op) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0 || !cls) return 0;
    const std::string c = cls;
    if (op == 0 || (op == 2 && !ui->hasClass(node, c))) ui->addClass(node, c);
    else if (op == 1 || op == 2) ui->removeClass(node, c);
    return ui->hasClass(node, c) ? 1 : 0;
}

extern "C" ME_EXPORT int32_t meUiHasClass(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* cls) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 && cls && ui->hasClass(node, cls) ? 1 : 0;
}

extern "C" ME_EXPORT void meUiFlash(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* cls, float seconds) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0 && cls) ui->flash(node, cls, seconds);
}

// id 0: takes the focus away.
extern "C" ME_EXPORT void meUiFocus(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    UiInstance* ui = docOf(host, isServer, doc);
    if (ui) ui->focus(id ? ui->resolve(id) : -1);
}

extern "C" ME_EXPORT void meUiSetImage(void* host, int32_t isServer, uint32_t doc, uint32_t id, uint64_t image) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setImage(node, image);
}

extern "C" ME_EXPORT void meUiSetOptions(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* const* options, int32_t count) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0) return;
    std::vector<std::string> list;
    for (int32_t i = 0; options && i < count; ++i) list.emplace_back(options[i] ? options[i] : "");
    ui->setOptions(node, std::move(list));
}

extern "C" ME_EXPORT void meUiSetTag(void* host, int32_t isServer, uint32_t doc, uint32_t id, int64_t tag) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->node(node).tag = tag;
}

extern "C" ME_EXPORT int64_t meUiGetTag(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 ? ui->tagOf(node) : 0;
}

// $variables of bindings: a number, or a text (text != null).
extern "C" ME_EXPORT void meUiSetVar(void* host, int32_t isServer, uint32_t doc, const char* name, double number, const char* text) {
    UiInstance* ui = docOf(host, isServer, doc);
    if (!ui || !name) return;
    ui->setVar(name, text ? Value::str(text) : Value::num(number));
}

// A copy of another document's root (a .meui used as a template: list items, cards) under `parent`.
// Returns the new element's id (0 on failure).
extern "C" ME_EXPORT uint32_t meUiInstantiate(void* host, int32_t isServer, uint32_t doc, uint64_t templateDocument, uint32_t parent,
                                             const char* name) {
    ME_UI_NODE(host, isServer, doc, parent);
    if (node < 0) return 0;
    const int i = ui->instantiate(templateDocument, node, name ? name : "");
    return i >= 0 ? ui->idOf(i) : 0;
}

extern "C" ME_EXPORT void meUiDestroy(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node > 0) ui->destroy(node);
}

extern "C" ME_EXPORT void meUiClearChildren(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->clearChildren(node);
}

extern "C" ME_EXPORT int32_t meUiChildCount(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 ? static_cast<int32_t>(ui->node(node).children.size()) : 0;
}

extern "C" ME_EXPORT uint32_t meUiChild(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t index) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0 || index < 0 || static_cast<size_t>(index) >= ui->node(node).children.size()) return 0;
    return ui->idOf(ui->node(node).children[static_cast<size_t>(index)]);
}

// The element's rectangle in document units (x, y, width, height); 0 if it has none yet.
extern "C" ME_EXPORT int32_t meUiGetRect(void* host, int32_t isServer, uint32_t doc, uint32_t id, float* xywh) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0 || !xywh) return 0;
    const Rect& r = ui->node(node).rect;
    xywh[0] = r.x;
    xywh[1] = r.y;
    xywh[2] = r.w;
    xywh[3] = r.h;
    return 1;
}

// 1 while the mouse is over UI that takes it (the game should not react to clicks then).
extern "C" ME_EXPORT int32_t meUiPointerOverUi(void* host, int32_t isServer) {
    UiWorld* w = worldOf(host, isServer);
    return w && w->pointerOverUi() ? 1 : 0;
}

// 1 while a text field has the keyboard.
extern "C" ME_EXPORT int32_t meUiTyping(void* host, int32_t isServer) {
    UiWorld* w = worldOf(host, isServer);
    if (!w) return 0;
    for (UiWorld::Doc& d : w->docs())
        if (d.visible() && d.ui->focused() >= 0 && d.ui->node(d.ui->focused()).desc.type == ElementType::InputField) return 1;
    return 0;
}

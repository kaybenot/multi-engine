// The C functions the package's C# assembly (MultiEngine.UI) calls with [DllImport("me.ui")].
// host: the ClientHost* of the calling world (isServer == 0); the server has no UI, so its calls do
// nothing. doc: the entity with the UiDocument. id: an element (name hash or handle, 0 = the root).
#include <algorithm>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/ui/UiLocalization.h"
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

// Copies a text (zero terminated, cut to capacity) and returns its full length in bytes.
int32_t copyOut(const std::string& t, char* buffer, int32_t capacity) {
    if (buffer && capacity > 0) {
        const size_t n = std::min(t.size(), static_cast<size_t>(capacity - 1));
        std::memcpy(buffer, t.data(), n);
        buffer[n] = 0;
    }
    return static_cast<int32_t>(t.size());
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
    return node >= 0 && ui->isShown(node) && ui->wantsVisible(node) ? 1 : 0;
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

// Plays an animation by name (the document's, its style sheets', or a built-in one). 0 if there is none.
extern "C" ME_EXPORT int32_t meUiPlay(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* name) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 && name && ui->play(node, name) ? 1 : 0;
}

// name null or "": every animation.
extern "C" ME_EXPORT void meUiStop(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* name) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->stop(node, name ? std::string_view(name) : std::string_view());
}

extern "C" ME_EXPORT int32_t meUiIsPlaying(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* name) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 && ui->isPlaying(node, name ? std::string_view(name) : std::string_view()) ? 1 : 0;
}

// One property from one value to another (C# UiTweenProperty: 0 opacity, 1 translate, 2 scale, 3 background, 4 color,
// 5 tint). from / to: 4 floats (x y for vectors, r g b a for colors). Flags: 1 alternate, 2 hold.
extern "C" ME_EXPORT void meUiTween(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* name, int32_t property, const float* from,
                                    const float* to, float duration, float delay, int32_t easing, int32_t repeat, int32_t flags) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0 || !from || !to) return;
    auto a = std::make_shared<AnimationDesc>();
    a->name = name ? name : "tween";
    a->duration = std::max(0.0f, duration);
    a->delay = std::max(0.0f, delay);
    a->easing = easing >= 0 && easing < static_cast<int32_t>(Easing::Count) ? static_cast<Easing>(easing) : Easing::Out;
    a->repeat = std::max(0, repeat);
    a->alternate = (flags & 1) != 0;
    a->hold = (flags & 2) != 0;
    AnimationKey k0, k1;
    k1.time = 1.0f;
    auto set = [&](AnimationKey& k, const float* v) {
        const Color c{v[0], v[1], v[2], v[3]};
        switch (property) {
            case 0: k.opacity = v[0]; break;
            case 1: k.translate = Vec2{v[0], v[1]}; break;
            case 2: k.scale = Vec2{v[0], v[1]}; break;
            case 3: k.background = ColorValue{c, {}}; break;
            case 4: k.color = ColorValue{c, {}}; break;
            case 5: k.tint = ColorValue{c, {}}; break;
            default: break;
        }
    };
    set(k0, from);
    set(k1, to);
    a->keys = {k0, k1};
    ui->play(node, std::move(a));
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

// ListView: how many items it has.
extern "C" ME_EXPORT void meUiListSetCount(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t count) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setListCount(node, count);
}

extern "C" ME_EXPORT int32_t meUiListCount(void* host, int32_t isServer, uint32_t doc, uint32_t id) {
    ME_UI_NODE(host, isServer, doc, id);
    return node >= 0 ? ui->listCount(node) : 0;
}

// ListView: one field of one item (item.<field> in the rows' bindings); text null: the number.
extern "C" ME_EXPORT void meUiListSetItem(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t item, const char* field, double number,
                                          const char* text) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0 && field) ui->setListItem(node, item, field, text ? Value::str(text) : Value::num(number));
}

extern "C" ME_EXPORT void meUiListScrollTo(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t item) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->scrollToItem(node, item);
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

// Layout from code: the offset from the anchor point and the fixed size of an element placed by its anchors.
extern "C" ME_EXPORT void meUiSetPosition(void* host, int32_t isServer, uint32_t doc, uint32_t id, float x, float y) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setPosition(node, {x, y});
}

extern "C" ME_EXPORT void meUiSetSize(void* host, int32_t isServer, uint32_t doc, uint32_t id, float width, float height) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node >= 0) ui->setSize(node, {width, height});
}

// The pointer in document units; 1 while it is over the document's view (and no document above took it).
extern "C" ME_EXPORT int32_t meUiGetPointer(void* host, int32_t isServer, uint32_t doc, float* xy) {
    UiInstance* ui = docOf(host, isServer, doc);
    if (!ui || !xy) return 0;
    Vec2 p;
    const bool over = ui->pointer(p);
    xy[0] = p.x;
    xy[1] = p.y;
    return over ? 1 : 0;
}

// The element at a point of the document (the one pointer events would name); 0 when there is none.
extern "C" ME_EXPORT int32_t meUiElementAt(void* host, int32_t isServer, uint32_t doc, float x, float y, uint32_t* id) {
    UiInstance* ui = docOf(host, isServer, doc);
    if (!ui || !id) return 0;
    const int node = ui->hitTest({x, y});
    if (node < 0) return 0;
    *id = ui->idOf(node);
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

// ---------------------------------------------------------------- charts (C#: UiChart, ChartSeries)

// A series of a Chart by name: its index; created (filled by code) when `create` and missing. -1 if none.
extern "C" ME_EXPORT int32_t meUiChartSeries(void* host, int32_t isServer, uint32_t doc, uint32_t id, const char* name, int32_t create) {
    ME_UI_NODE(host, isServer, doc, id);
    ChartData* chart = node >= 0 ? ui->chart(node) : nullptr;
    if (!chart || !name) return -1;
    return chart->find(name, create != 0);
}

extern "C" ME_EXPORT void meUiChartPush(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t series, float value) {
    ME_UI_NODE(host, isServer, doc, id);
    ChartData* chart = node >= 0 ? ui->chart(node) : nullptr;
    if (chart && series >= 0 && static_cast<size_t>(series) < chart->series.size()) chart->series[static_cast<size_t>(series)].push(value);
}

extern "C" ME_EXPORT void meUiChartSetData(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t series, const float* values, int32_t count) {
    ME_UI_NODE(host, isServer, doc, id);
    ChartData* chart = node >= 0 ? ui->chart(node) : nullptr;
    if (chart && series >= 0 && static_cast<size_t>(series) < chart->series.size() && (values || count == 0))
        chart->series[static_cast<size_t>(series)].setData(std::span<const float>(values, static_cast<size_t>(std::max(count, 0))));
}

// series -1: every series
extern "C" ME_EXPORT void meUiChartClear(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t series) {
    ME_UI_NODE(host, isServer, doc, id);
    ChartData* chart = node >= 0 ? ui->chart(node) : nullptr;
    if (!chart) return;
    for (size_t k = 0; k < chart->series.size(); ++k)
        if (series < 0 || static_cast<size_t>(series) == k) chart->series[k].clear();
}

// How many values the chart shows (2..1024); the series start over.
extern "C" ME_EXPORT void meUiChartSetWindow(void* host, int32_t isServer, uint32_t doc, uint32_t id, int32_t window) {
    ME_UI_NODE(host, isServer, doc, id);
    if (node < 0 || !ui->chart(node)) return;
    ChartDesc desc = ui->node(node).desc.chart;
    desc.window = std::clamp(window, 2, 1024);
    ui->node(node).desc.chart.window = desc.window;
    ui->chart(node)->configure(desc);
}

// ---------------------------------------------------------------- debug HUD (C#: DebugHud)

namespace {
DebugHud* hudOf(void* host, int32_t isServer) {
    UiWorld* w = worldOf(host, isServer);
    return w ? &w->hud() : nullptr;
}
}  // namespace

extern "C" ME_EXPORT void meUiHudText(void* host, int32_t isServer, const char* text) {
    if (DebugHud* hud = hudOf(host, isServer)) hud->text(text ? text : "");
}

extern "C" ME_EXPORT void meUiHudValue(void* host, int32_t isServer, const char* label, double value, const char* unit) {
    if (DebugHud* hud = hudOf(host, isServer)) hud->value(label ? label : "", value, unit ? unit : "");
}

extern "C" ME_EXPORT void meUiHudMetric(void* host, int32_t isServer, int32_t metric) {
    if (DebugHud* hud = hudOf(host, isServer); hud && metric >= 0) hud->metric(static_cast<perf::MetricId>(metric));
}

// A graph: of a metric (metric >= 0) or of `values`. kind: ChartKind; min / max: the range (max <= min:
// automatic; min 0 and max > 0: automatic, at least up to max); thresholds t1 / t2 (0 = none) color the bars.
extern "C" ME_EXPORT void meUiHudGraph(void* host, int32_t isServer, const char* label, int32_t metric, const float* values, int32_t count,
                                       int32_t kind, float min, float max, float t1, float t2) {
    DebugHud* hud = hudOf(host, isServer);
    if (!hud) return;
    ChartDesc look;
    look.kind = static_cast<ChartKind>(std::clamp(kind, 0, static_cast<int32_t>(ChartKind::Sparkline)));
    if (max > min) {
        look.range = min == 0.0f ? ChartRange::AutoWithMin : ChartRange::Fixed;
        look.min = min;
        look.max = max;
    }
    if (t1 > 0) look.thresholds.push_back({t1, {}, ""});
    if (t2 > 0) look.thresholds.push_back({t2, {}, ""});
    look.colorByThreshold = !look.thresholds.empty();
    look.window = 120;
    if (metric >= 0) hud->graph(label ? label : "", static_cast<perf::MetricId>(metric), look);
    else hud->graph(label ? label : "", std::span<const float>(values, values ? static_cast<size_t>(std::max(count, 0)) : 0), look);
}

// corner: 0 top left, 1 top right, 2 bottom left, 3 bottom right; visible: 0 / 1 (-1: unchanged)
extern "C" ME_EXPORT void meUiHudSettings(void* host, int32_t isServer, int32_t corner, int32_t visible) {
    DebugHud* hud = hudOf(host, isServer);
    if (!hud) return;
    if (corner >= 0 && corner <= 3) hud->setCorner(static_cast<DebugHud::Corner>(corner));
    if (visible >= 0) hud->setVisible(visible != 0);
}

// ---------------------------------------------------------------- localization (C# Loc; no world needed)

// A key's string in the current language with {$name} values filled in; returns its full length in bytes.
extern "C" ME_EXPORT int32_t meUiLocGet(const char* key, const char** names, const char** values, int32_t count, char* buffer, int32_t capacity) {
    if (!key) return 0;
    std::vector<std::pair<std::string, std::string>> v;
    for (int32_t i = 0; i < count; ++i)
        if (names && values && names[i]) v.emplace_back(names[i], values[i] ? values[i] : "");
    return copyOut(formatLocalized(key, v), buffer, capacity);
}

extern "C" ME_EXPORT int32_t meUiLocHas(const char* key) { return key && Localization::instance().find(key) ? 1 : 0; }

extern "C" ME_EXPORT void meUiLocSetLanguage(const char* code) {
    refreshLocalization();  // the tables first, so the first choice is not replaced by the system's language
    Localization::instance().setLanguage(code ? code : "");
}

extern "C" ME_EXPORT int32_t meUiLocLanguage(char* buffer, int32_t capacity) {
    refreshLocalization();
    Localization& loc = Localization::instance();
    const int match = Localization::bestMatch(loc.tables(), loc.language());
    return copyOut(match >= 0 ? loc.tables()[static_cast<size_t>(match)].code : loc.fallback(), buffer, capacity);
}

// The languages with a table: "code\tname\tenglish name\n" each.
extern "C" ME_EXPORT int32_t meUiLocLanguages(char* buffer, int32_t capacity) {
    refreshLocalization();
    std::string out;
    for (const StringTable& t : Localization::instance().tables()) out += t.code + "\t" + t.name + "\t" + t.englishName + "\n";
    return copyOut(out, buffer, capacity);
}

extern "C" ME_EXPORT uint64_t meUiLocVersion() { return Localization::instance().version(); }

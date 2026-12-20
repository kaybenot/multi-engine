// ListView tests: rows only for what is in view, reused while scrolling, item.X bindings, selection, columns,
// row templates from another document, and the editor's preview rows.
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "me/testing/Check.h"
#include "me/ui/UiInstance.h"
#include "UiTestSupport.h"

using namespace me::ui;
using namespace me::ui::testing;

namespace {

const char* kListDoc = R"({"scaler": {"mode": "constant", "reference": [400, 300]},
    "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "ListView", "name": "Items", "itemSize": 40, "layout": {"position": [0, 0], "size": [200, 200], "anchorMin": [0, 0], "anchorMax": [0, 0],
         "pivot": [0, 0], "gap": 10}, "children": [
            {"type": "Panel", "name": "Row", "style": {"background": "#333333"}, "children": [
                {"type": "Text", "name": "Label", "bind": {"text": "{item.index}: {item.name}"}},
                {"type": "Button", "name": "Use", "text": "Use", "layout": {"position": [150, 0], "size": [40, 40], "anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0]}}
            ]}
        ]}
    ]}})";

int visibleRows(const UiInstance& ui, int list) {
    int n = 0;
    for (int c : ui.node(list).children)
        if (ui.node(c).alive && ui.node(c).visible) ++n;
    return n;
}

int rowShowing(const UiInstance& ui, int list, int item) {
    for (int c : ui.node(list).children)
        if (ui.node(c).visible && ui.node(c).listIndex == item) return c;
    return -1;
}

std::string labelOf(const UiInstance& ui, int row) { return ui.node(ui.node(row).children[0]).text; }

void testListView() {
    TestResources res;
    auto doc = parse(kListDoc);
    CHECK(doc != nullptr);
    if (!doc) return;
    UiInstance ui;
    Recorder host;
    ui.setHost(&host);
    ui.load(doc, res);
    ui.setView(400, 300);
    ui.layout();
    const int list = ui.find("Items");
    CHECK(ui.problems().empty());
    CHECK(ui.node(list).children.empty() && ui.listCount(list) == 0);  // the row is a template, not a child
    CHECK(ui.node(list).value == -1.0f);

    // 1000 items: only the rows in view exist (200 high, a row every 50: 4 in view + 1 coming in)
    ui.setListCount(list, 1000);
    for (int i = 0; i < 1000; ++i) ui.setListItem(list, i, "name", Value::str("Item " + std::to_string(i)));
    ui.layout();
    CHECK(visibleRows(ui, list) == 5);
    CHECK(ui.node(list).children.size() == 5);
    int row = rowShowing(ui, list, 0);
    CHECK(row >= 0 && labelOf(ui, row) == "0: Item 0");
    CHECK(near(ui.node(rowShowing(ui, list, 2)).rect.y, 100.0f));
    CHECK(near(ui.node(list).contentSize.y, 1000 * 50 - 10.0f));

    // scrolling reuses the rows: no new ones, and the texts follow at once
    UiInputFrame f = at(100.0f, 100.0f);
    f.wheel.y = -10.0f;
    ui.processInput(f);
    ui.layout();
    CHECK(ui.node(list).children.size() == 5);
    const float scroll = ui.node(list).scroll.y;
    const int first = static_cast<int>(scroll / 50.0f);
    CHECK(scroll > 0.0f && rowShowing(ui, list, 0) < 0);
    row = rowShowing(ui, list, first);
    CHECK(row >= 0 && labelOf(ui, row) == std::to_string(first) + ": Item " + std::to_string(first));
    CHECK(near(ui.node(row).rect.y, first * 50.0f - scroll));

    // scrolled to the end: clamped, the last item shows
    ui.scrollToItem(list, 999);
    ui.layout();
    row = rowShowing(ui, list, 999);
    CHECK(row >= 0 && near(ui.node(row).rect.bottom(), 200.0f));
    ui.scrollToItem(list, 10);
    ui.layout();
    CHECK(rowShowing(ui, list, 10) >= 0 && near(ui.node(rowShowing(ui, list, 10)).rect.y, 0.0f));

    // a press on a row selects its item (UiValueChanged); a button in a row: its click has the item as the tag
    row = rowShowing(ui, list, 11);
    const Vec2 c = ui.node(row).rect.center();
    UiInputFrame press = at(c.x - 60.0f, c.y);
    ui.processInput(press);
    press.pressed = press.down = true;
    ui.processInput(press);
    press.pressed = press.down = false;
    press.released = true;
    ui.processInput(press);
    CHECK(ui.node(list).value == 11.0f && host.has("change Items"));
    ui.update(0.0f, nullptr);
    CHECK((ui.node(row).styleState & kStateSelected) != 0);
    CHECK((ui.node(rowShowing(ui, list, 12)).styleState & kStateSelected) == 0);
    const int use = ui.node(rowShowing(ui, list, 12)).children[1];
    CHECK(ui.tagOf(use) == 12 && ui.itemOf(use) == 12);
    UiInstance::Scope scope(ui, use, nullptr);
    Value v;
    CHECK(scope.lookup("item.name", v) && v.asText() == "Item 12");
    CHECK(scope.lookup("item.selected", v) && v.asNumber() == 0.0);
    CHECK(scope.lookup("item.missing", v) && v.asText().empty());

    // fewer items: rows past the end hide
    ui.setListCount(list, 2);
    ui.layout();
    CHECK(visibleRows(ui, list) == 2 && ui.node(list).scroll.y == 0.0f);
    CHECK(labelOf(ui, rowShowing(ui, list, 1)) == "1: Item 1");
    ui.setListItem(list, 1, "name", Value::str("Shield"));
    ui.update(0.0f, nullptr);
    CHECK(labelOf(ui, rowShowing(ui, list, 1)) == "1: Shield");
    ui.setListItem(list, 4, "name", Value::str("Bow"));  // past the count: adds items
    CHECK(ui.listCount(list) == 5);
}

void testListColumnsAndTemplates() {
    TestResources res;
    res.docs[0x77] = parse(R"({"root": {"type": "Panel", "name": "Slot", "children": [{"type": "Text", "name": "Count", "bind": {"text": "x{item.count}"}}]}})");
    auto doc = parse(R"({"scaler": {"mode": "constant", "reference": [400, 300]},
        "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
            {"type": "ListView", "name": "Grid", "itemSize": 50, "columns": 4, "template": "0000000000000077",
             "layout": {"position": [0, 0], "size": [230, 100], "anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "gap": 10}}
        ]}})");
    CHECK(doc != nullptr);
    if (!doc) return;
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(400, 300);
    const int grid = ui.find("Grid");
    CHECK(ui.problems().empty());
    for (int i = 0; i < 40; ++i) ui.setListItem(grid, i, "count", Value::num(i * 2));
    ui.layout();
    // 4 per row, 50 wide (230 - 3 gaps of 10, over 4), rows every 60: 2 in view + 1 coming = 12 slots
    CHECK(visibleRows(ui, grid) == 12);
    const int slot5 = rowShowing(ui, grid, 5);  // second row, second column
    CHECK(slot5 >= 0 && near(ui.node(slot5).rect.x, 60.0f) && near(ui.node(slot5).rect.y, 60.0f) && near(ui.node(slot5).rect.w, 50.0f));
    CHECK(ui.node(ui.node(slot5).children[0]).text == "x10");

    // the editor previews a list with no items as a few rows
    UiInstance preview;
    preview.setPreview(true);
    preview.load(doc, res);
    preview.setView(400, 300);
    preview.layout();
    CHECK(visibleRows(preview, preview.find("Grid")) == 8);

    // a list without a row says so
    UiInstance empty;
    empty.load(parse(R"({"root": {"type": "ListView", "name": "Nothing"}})"), res);
    CHECK(!empty.problems().empty());

    // the JSON keeps itemSize and columns
    DocumentDesc again;
    CHECK(fromJson(toJson(*doc), again) && again == *doc);
    CHECK(again.root.children[0].itemSize == 50.0f && again.root.children[0].columns == 4);
}

}  // namespace

void runListTests() {
    testListView();
    testListColumnsAndTemplates();
}

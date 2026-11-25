#pragma once
// The editor's UI as data, for an AI assistant (editor_ui_tree, editor_state, editor_ui_action; docs/design/agent-mode.md).
//
// One frame is recorded on request: ImGui's item hooks (cmake/imgui/ImGuiHooks.cpp, the observer pair) report every
// item with an id - its window, rectangle, label and state (checkable, openable, edited) - and ImGui's own log, on
// for that frame only, collects every text drawn, so the text between two items belongs to the first: the value of a
// field, the preview of a combo, the message of a dialog. Every window drawn (editor, packages, C# Editor API) is
// covered without registering anything. Nothing runs while no recording is asked for.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct ImGuiContext;
struct ImGuiWindow;

namespace me::editor {

struct UiItem {
    uint32_t id = 0;
    int window = -1;        // index into UiRecording::windows
    float x = 0, y = 0, w = 0, h = 0;  // UI units, from the top-left corner of the editor's window
    bool clipped = false;   // outside its window's visible area (scrolled away)
    bool disabled = false;
    bool hasInfo = false;   // the widget reported its label and state
    int status = 0;         // ImGuiItemStatusFlags
    std::string label;      // as given to ImGui ("Save##scene"): see displayLabel()
    std::string rowLabel;   // a property row's label (Inspector) when the widget is in its value column
    uint32_t table = 0;     // the table (and row) it is in: widgets of one row with one label get [0], [1], ...
    int row = -1;
    std::string text;       // what was drawn for it (log decorations included: [button], {value}, [x], >node)
    uint32_t stackTop = 0;  // the id on top of its window's id stack when it was added
    int depth = 0;          // how many ids were on that stack
    bool pushed = false;    // an open tree node / tab whose children follow (its id was pushed)
    int parent = -1;        // the tree node / tab / header it is under (index), or -1
    std::string type;       // button, checkbox, radio, field, combo, treeNode, header, tab, menu, menuItem, option, item
    std::string displayLabel;
    std::string value;      // the text of a field / combo, "" when none
    std::string path;       // Window/Section/.../Label
};

struct UiWindow {
    uint32_t id = 0;
    std::string name;     // ImGui's name ("Inspector###Inspector", "##Menu_00")
    std::string title;    // what the user reads ("Inspector")
    std::string key;      // the editor's window id after ### ("Inspector"), or the title
    std::string kind;     // window, popup, modal, menu, combo, tooltip, menuBar
    float x = 0, y = 0, w = 0, h = 0;
    bool focused = false;
    bool onTop = true;    // drawn with its widgets (false: a docked tab behind another one, or collapsed)
    int root = -1;        // child windows: the window they are in (their items are listed there)
    uint32_t openerId = 0;   // popups: the item that opened them (a menu, a combo, a button)
    std::string opener;      // ... and its label
    std::string text;        // text drawn in it outside items (a dialog's message)
    std::vector<int> items;  // indices into UiRecording::items (also those of its child windows)
};

struct UiRecording {
    std::vector<UiWindow> windows;
    std::vector<UiItem> items;
    uint32_t hoveredId = 0, activeId = 0, focusedWindow = 0;
    int frame = 0;

    // Items by path, id ("0x1a2b3c4d"), or label; `candidates` gets every match when there is more than one.
    std::vector<int> find(const std::string& target, std::string* how = nullptr) const;
    int findWindow(const std::string& titleOrId) const;
    // JSON of the tree: one window (or all, -1), at most maxItems items, maxDepth levels under the window.
    nlohmann::json toJson(int window, int maxItems, int maxDepth, bool visibleOnly) const;
    nlohmann::json itemJson(int index) const;
};

class UiRecorder {
public:
    // Asks for a recording of the next frame; `done` runs at its end (main thread) with it.
    void request(std::function<void(const UiRecording&)> done);
    bool pending() const { return !waiting_.empty() || recording_; }

    // The frame (main loop): beginFrame right after ImGui::NewFrame, endFrame after the last window, before Render.
    void beginFrame();
    void endFrame();

    // The last finished recording (empty before the first).
    const UiRecording& last() const { return last_; }

private:
    friend struct UiRecorderHooks;
    std::vector<std::function<void(const UiRecording&)>> waiting_, running_;
    bool recording_ = false;
    bool ownLog_ = false;  // the ImGui log was started by us (not by someone copying text)
    UiRecording current_, last_;
    struct Event {
        size_t logPos;
        int item;    // >= 0: an item
        int window;  // >= 0: a window began (text up to the next event is the window's)
    };
    std::vector<Event> events_;
    int frames_ = 0;
    int windowOf(ImGuiWindow* window);
    void finish();
};

}  // namespace me::editor

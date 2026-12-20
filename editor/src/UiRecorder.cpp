// The editor's UI recorded for one frame (UiRecorder.h, docs/design/agent-mode.md).
#include "UiRecorder.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

#include "me/editor/Undo.h"

// imgui.dll: cmake/imgui/ImGuiHooks.cpp
using MeImGuiItemAdd = void (*)(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item);
using MeImGuiItemInfo = void (*)(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags);
IMGUI_API void meImGuiSetItemObserver(ImGuiContext* ctx, MeImGuiItemAdd add, MeImGuiItemInfo info);

namespace me::editor {

using nlohmann::json;

namespace {

UiRecorder* g_recorder = nullptr;
std::unordered_map<uint32_t, int> g_windowIndex;  // ImGui window id -> UiRecording::windows index (this frame)
std::unordered_map<uint32_t, int> g_itemIndex;    // item id -> its last index (this frame)

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// one line: newlines and runs of spaces become one space (and the table columns ImGui's log marks with '|')
std::string oneLine(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool space = false;
    for (char c : s) {
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ' || c == '|') {
            space = !out.empty();
            continue;
        }
        if (space) out.push_back(' ');
        space = false;
        out.push_back(c);
    }
    return out;
}

// "Save##scene" -> "Save", "Inspector###Inspector" -> "Inspector"
std::string visiblePart(const std::string& label) {
    const size_t hash = label.find("##");
    return hash == std::string::npos ? label : label.substr(0, hash);
}

std::string shorten(std::string s, size_t max) {
    if (s.size() <= max) return s;
    s.resize(max);
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();  // whole UTF-8 characters
    if (!s.empty()) s.pop_back();
    return s + "...";
}

char hexId[16];
const char* idText(uint32_t id) {
    std::snprintf(hexId, sizeof(hexId), "0x%08x", id);
    return hexId;
}

}  // namespace

struct UiRecorderHooks {
    static void add(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item) {
        UiRecorder* r = g_recorder;
        if (!r || !r->recording_ || !ctx->CurrentWindow || id == 0) return;
        ImGuiWindow* w = ctx->CurrentWindow;
        const int wi = r->windowOf(w);
        UiItem it;
        it.id = id;
        it.window = r->current_.windows[static_cast<size_t>(wi)].root >= 0 ? r->current_.windows[static_cast<size_t>(wi)].root : wi;
        const ImRect rect = item ? item->Rect : bb;
        it.x = rect.Min.x;
        it.y = rect.Min.y;
        it.w = rect.GetWidth();
        it.h = rect.GetHeight();
        const ImRect clip = item && (item->StatusFlags & ImGuiItemStatusFlags_HasClipRect) ? item->ClipRect : w->ClipRect;
        it.clipped = !clip.Overlaps(rect) || rect.GetWidth() <= 0 || rect.GetHeight() <= 0;
        it.disabled = item && (item->ItemFlags & ImGuiItemFlags_Disabled) != 0;
        it.stackTop = w->IDStack.empty() ? 0 : w->IDStack.back();
        it.depth = w->IDStack.Size;
        // a property row (ui::propertyRow): the widgets in its value column are named after the row
        if (ImGuiTable* table = ctx->CurrentTable; table && table->CurrentColumn > 0) {
            it.rowLabel = ui::undoRowLabelNow();
            it.table = table->ID;
            it.row = table->CurrentRow;
        }
        const int index = static_cast<int>(r->current_.items.size());
        r->current_.items.push_back(std::move(it));
        r->current_.windows[static_cast<size_t>(r->current_.items.back().window)].items.push_back(index);
        g_itemIndex[id] = index;
        r->events_.push_back({static_cast<size_t>(ctx->LogBuffer.size()), index, -1});
    }

    static void info(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags flags) {
        UiRecorder* r = g_recorder;
        if (!r || !r->recording_ || !ctx->CurrentWindow) return;
        ImGuiWindow* w = ctx->CurrentWindow;
        if (id == w->ID) {  // a window began: text up to the next item is its own
            const int wi = r->windowOf(w);
            r->events_.push_back({static_cast<size_t>(ctx->LogBuffer.size()), -1, wi});
            return;
        }
        auto found = g_itemIndex.find(id);
        if (found == g_itemIndex.end()) return;
        UiItem& it = r->current_.items[static_cast<size_t>(found->second)];
        it.hasInfo = true;
        it.status = flags;
        if (label) it.label = label;
        // an open tree node / tab pushes its id before it reports: its children follow
        it.pushed = (flags & ImGuiItemStatusFlags_Opened) && !w->IDStack.empty() && w->IDStack.back() == id;
    }
};

int UiRecorder::windowOf(ImGuiWindow* w) {
    auto it = g_windowIndex.find(w->ID);
    if (it != g_windowIndex.end()) return it->second;
    UiWindow rec;
    rec.id = w->ID;
    rec.name = w->Name ? w->Name : "";
    const ImGuiWindowFlags f = w->Flags;
    if (f & ImGuiWindowFlags_Tooltip) rec.kind = "tooltip";
    else if (f & ImGuiWindowFlags_Modal) rec.kind = "modal";
    else if ((f & ImGuiWindowFlags_ChildMenu) || rec.name.rfind("##Menu_", 0) == 0) rec.kind = "menu";
    else if (rec.name.rfind("##Combo_", 0) == 0) rec.kind = "combo";
    else if (f & ImGuiWindowFlags_Popup) rec.kind = "popup";
    else if (rec.name == "##MainMenuBar") rec.kind = "menuBar";
    else if ((f & ImGuiWindowFlags_ChildWindow) && !w->DockIsActive) rec.kind = "child";  // (a docked window is a child of its dock node)
    else rec.kind = "window";
    rec.onTop = !w->SkipItems && !w->Hidden && !w->Collapsed;
    const size_t ids = rec.name.find("###");
    rec.title = trim(visiblePart(rec.name));
    rec.key = ids != std::string::npos ? rec.name.substr(ids + 3) : rec.title;
    if (rec.kind == "menuBar") rec.title = rec.key = "MainMenu";
    rec.x = w->Pos.x;
    rec.y = w->Pos.y;
    rec.w = w->Size.x;
    rec.h = w->Size.y;
    if (rec.kind == "child") {
        ImGuiWindow* root = w->RootWindow ? w->RootWindow : w;
        if (root != w) {
            rec.root = windowOf(root);
            const int rr = current_.windows[static_cast<size_t>(rec.root)].root;
            if (rr >= 0) rec.root = rr;
        }
    }
    const int index = static_cast<int>(current_.windows.size());
    current_.windows.push_back(std::move(rec));
    g_windowIndex[w->ID] = index;
    return index;
}

void UiRecorder::request(std::function<void(const UiRecording&)> done) { waiting_.push_back(std::move(done)); }

void UiRecorder::beginFrame() {
    ++frames_;
    if (waiting_.empty()) return;
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->CurrentWindow) return;
    running_.swap(waiting_);
    waiting_.clear();
    recording_ = true;
    current_ = UiRecording{};
    current_.frame = frames_;
    events_.clear();
    g_windowIndex.clear();
    g_itemIndex.clear();
    g_recorder = this;
    meImGuiSetItemObserver(ctx, &UiRecorderHooks::add, &UiRecorderHooks::info);
    // every text drawn this frame goes into ImGui's log buffer (depth 0: nothing is opened for the log)
    ownLog_ = !ctx->LogEnabled;
    if (ownLog_) {
        ctx->LogBuffer.clear();
        ImGui::LogToBuffer(0);
    }
}

void UiRecorder::endFrame() {
    if (!recording_) return;
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    meImGuiSetItemObserver(ctx, nullptr, nullptr);
    g_recorder = nullptr;
    recording_ = false;
    std::string log;
    if (ownLog_ && ctx) {
        log.assign(ctx->LogBuffer.c_str(), static_cast<size_t>(ctx->LogBuffer.size()));
        ImGui::LogFinish();
        ctx->LogBuffer.clear();
    }
    UiRecording& rec = current_;
    // the text drawn between one event and the next belongs to the first
    for (size_t i = 0; i < events_.size(); ++i) {
        const size_t from = std::min(events_[i].logPos, log.size());
        const size_t to = i + 1 < events_.size() ? std::min(events_[i + 1].logPos, log.size()) : log.size();
        if (to <= from) continue;
        const std::string piece = log.substr(from, to - from);
        if (events_[i].item >= 0) rec.items[static_cast<size_t>(events_[i].item)].text += piece;
        else if (events_[i].window >= 0) {
            UiWindow& w = rec.windows[static_cast<size_t>(events_[i].window)];
            UiWindow& target = w.root >= 0 ? rec.windows[static_cast<size_t>(w.root)] : w;
            target.text += piece;
        }
    }
    if (ctx) {
        rec.hoveredId = ctx->HoveredId ? ctx->HoveredId : ctx->HoveredIdPreviousFrame;
        rec.activeId = ctx->ActiveId;
        ImGuiWindow* nav = ctx->NavWindow ? (ctx->NavWindow->RootWindow ? ctx->NavWindow->RootWindow : ctx->NavWindow) : nullptr;
        rec.focusedWindow = nav ? nav->ID : 0;
        for (UiWindow& w : rec.windows) w.focused = w.id == rec.focusedWindow;
        // popups: who opened them (a menu or a context menu has the opener's id, a combo a hash of it)
        for (const ImGuiPopupData& p : ctx->OpenPopupStack) {
            if (!p.Window) continue;
            auto wi = g_windowIndex.find(p.Window->ID);
            if (wi == g_windowIndex.end()) continue;
            UiWindow& w = rec.windows[static_cast<size_t>(wi->second)];
            w.openerId = p.PopupId;
            auto opener = g_itemIndex.find(p.PopupId);
            if (opener == g_itemIndex.end() && w.kind == "combo")
                for (const auto& [id, index] : g_itemIndex)
                    if (ImHashStr("##ComboPopup", 0, id) == p.PopupId) opener = g_itemIndex.find(id);
            if (opener != g_itemIndex.end()) {
                const UiItem& it = rec.items[static_cast<size_t>(opener->second)];
                w.openerId = it.id;
                std::string label = visiblePart(it.label);
                if (label.empty()) label = trim(oneLine(it.text));
                w.opener = label;
            }
        }
    }
    // the title bar's own id (a window's move handle) is drawn before the window's text: that text is the window's
    for (UiItem& it : rec.items) {
        UiWindow& w = rec.windows[static_cast<size_t>(it.window)];
        if (it.hasInfo || it.text.empty() || w.kind == "child") continue;
        if (std::fabs(it.y - w.y) <= 1.0f && it.w >= w.w - 2.0f) {
            w.text += " " + it.text;
            it.text.clear();
        }
    }
    // types, labels, values
    for (UiItem& it : rec.items) {
        const UiWindow& w = rec.windows[static_cast<size_t>(it.window)];
        const std::string text = trim(oneLine(it.text));
        it.text = text;
        const bool inMenu = w.kind == "menu" || w.kind == "menuBar";
        const int s = it.status;
        if (it.hasInfo && (s & ImGuiItemStatusFlags_Checkable)) {
            if (text.rfind("[x]", 0) == 0 || text.rfind("[ ]", 0) == 0 || text.rfind("[~]", 0) == 0) it.type = "checkbox";
            else it.type = inMenu || w.kind == "popup" ? "menuItem" : "selectable";
        } else if (it.hasInfo && (s & ImGuiItemStatusFlags_Openable)) {
            if (inMenu) it.type = "menu";
            else if (text.rfind("###", 0) == 0) it.type = "header";
            else it.type = "treeNode";
        } else if (text.rfind("/", 0) == 0 && text.find('\\') != std::string::npos) {
            it.type = "tab";
        } else if (it.hasInfo && (s & ImGuiItemStatusFlags_Inputable)) {
            it.type = "field";
        } else if (text.rfind("{", 0) == 0) {
            it.type = it.hasInfo ? "field" : "combo";
        } else if (text.rfind("(x)", 0) == 0 || text.rfind("( )", 0) == 0) {
            it.type = "radio";
        } else if (w.kind == "combo" && it.hasInfo) {
            it.type = "option";
        } else if (it.hasInfo) {
            it.type = (w.kind == "popup" || inMenu) && text.rfind("[", 0) != 0 ? "menuItem" : "button";
        } else {
            it.type = "item";
        }
        // the value of a field / combo: its {text}
        if ((it.type == "field" || it.type == "combo") && text.rfind("{", 0) == 0) {
            const size_t close = text.find('}');
            it.value = trim(close == std::string::npos ? text.substr(1) : text.substr(1, close - 1));
        }
        std::string label = visiblePart(it.label);
        if (label.empty()) label = it.rowLabel;
        if (label.empty()) {  // from what was drawn, without the log's decorations
            std::string t = text;
            if (it.type == "combo" || it.type == "field") {
                const size_t close = t.find('}');
                t = close == std::string::npos ? std::string() : trim(t.substr(close + 1));
            } else if (it.type == "tab") {
                t = t.substr(1, t.find('\\') == std::string::npos ? std::string::npos : t.find('\\') - 1);
            } else if (t.rfind("[", 0) == 0) {
                const size_t close = t.find(']');
                if (close != std::string::npos) t = t.substr(1, close - 1);
            } else if (t.rfind("###", 0) == 0) {  // a framed header: ###label###
                t = t.substr(3);
                const size_t close = t.find("###");
                if (close != std::string::npos) t = t.substr(0, close);
            } else if (t.rfind(">", 0) == 0) {  // a tree node
                t = t.substr(1);
            }
            label = shorten(trim(t), 80);
        }
        if (label.empty() && !it.label.empty()) {  // the hidden part of "##name", when it says something
            const std::string hidden = it.label.substr(it.label.find("##") == std::string::npos ? 0 : it.label.find("##") + 2);
            if (hidden.size() > 1 && !std::isdigit(static_cast<unsigned char>(hidden[0]))) label = hidden;
        }
        it.displayLabel = label;
    }
    // widgets of one property row (a vector's x, y, z): Position[0], Position[1], Position[2]
    {
        std::unordered_map<std::string, std::vector<int>> rows;
        for (size_t i = 0; i < rec.items.size(); ++i) {
            const UiItem& it = rec.items[i];
            if (it.rowLabel.empty() || it.displayLabel != it.rowLabel || it.type == "item") continue;
            rows[std::to_string(it.table) + "/" + std::to_string(it.row) + "/" + it.rowLabel].push_back(static_cast<int>(i));
        }
        for (auto& [key, list] : rows) {
            std::vector<uint32_t> ids;
            for (int i : list)
                if (std::find(ids.begin(), ids.end(), rec.items[static_cast<size_t>(i)].id) == ids.end()) ids.push_back(rec.items[static_cast<size_t>(i)].id);
            if (ids.size() < 2) continue;
            for (int i : list) {
                UiItem& it = rec.items[static_cast<size_t>(i)];
                const size_t n = static_cast<size_t>(std::find(ids.begin(), ids.end(), it.id) - ids.begin());
                it.displayLabel += "[" + std::to_string(n) + "]";
            }
        }
    }
    // parents: the open tree node / tab whose id is on top of the stack, else the last open header (a section: what
    // follows it in the window, until the next header at its level or a widget shallower on the id stack)
    {
        std::unordered_map<uint32_t, int> pushedById;
        std::unordered_map<int, std::vector<int>> headers;  // window -> open headers, outermost first
        for (size_t i = 0; i < rec.items.size(); ++i) {
            UiItem& it = rec.items[i];
            std::vector<int>& open = headers[it.window];
            const bool header = it.type == "header";
            // a header at the level of an open one (or above it) ends that section
            while (!open.empty()) {
                const UiItem& h = rec.items[static_cast<size_t>(open.back())];
                if ((header && it.depth <= h.depth) || it.depth < h.depth - 1) open.pop_back();
                else break;
            }
            auto p = pushedById.find(it.stackTop);
            if (p != pushedById.end() && rec.items[static_cast<size_t>(p->second)].window == it.window) it.parent = p->second;
            else if (!open.empty()) it.parent = open.back();
            if (it.pushed) pushedById[it.id] = static_cast<int>(i);
            if (header && (it.status & ImGuiItemStatusFlags_Opened)) open.push_back(static_cast<int>(i));
        }
    }
    // paths: Window[/Opener]/parents.../Label
    for (UiItem& it : rec.items) {
        std::vector<const std::string*> parts;
        int p = it.parent;
        for (int guard = 0; p >= 0 && guard < 16; ++guard) {
            parts.push_back(&rec.items[static_cast<size_t>(p)].displayLabel);
            p = rec.items[static_cast<size_t>(p)].parent;
        }
        const UiWindow& w = rec.windows[static_cast<size_t>(it.window)];
        std::string path = w.kind == "menu" || w.kind == "combo" || (w.kind == "popup" && !w.opener.empty()) ? (w.opener.empty() ? w.key : w.opener) : w.key;
        if (path.empty()) path = w.title.empty() ? w.name : w.title;
        for (auto q = parts.rbegin(); q != parts.rend(); ++q) path += "/" + **q;
        path += "/" + (it.displayLabel.empty() ? std::string(idText(it.id)) : it.displayLabel);
        it.path = std::move(path);
    }
    for (UiWindow& w : rec.windows) {
        // a tooltip's text is drawn without items: its own
        w.text = shorten(trim(oneLine(w.text)), 2000);
        if ((w.kind == "menu" || w.kind == "combo") && w.title.empty()) w.title = w.opener;
    }
    last_ = std::move(current_);
    current_ = UiRecording{};
    auto callbacks = std::move(running_);
    running_.clear();
    for (auto& done : callbacks) done(last_);
}

// ---------------------------------------------------------------- queries

std::vector<int> UiRecording::find(const std::string& target, std::string* how) const {
    std::vector<int> out;
    if (target.empty()) return out;
    if (target.rfind("0x", 0) == 0 || target.rfind("0X", 0) == 0) {
        const uint32_t id = static_cast<uint32_t>(std::strtoul(target.c_str() + 2, nullptr, 16));
        for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i)
            if (items[static_cast<size_t>(i)].id == id) return {i};
        if (how) *how = "id";
        return out;
    }
    const std::string t = lower(target);
    auto collect = [&](auto&& match) {
        std::vector<uint32_t> seen;
        for (size_t i = 0; i < items.size(); ++i) {
            if (!match(items[i])) continue;
            if (std::find(seen.begin(), seen.end(), items[i].id) != seen.end()) continue;  // the same item added twice
            seen.push_back(items[i].id);
            out.push_back(static_cast<int>(i));
        }
        return !out.empty();
    };
    if (collect([&](const UiItem& it) { return lower(it.path) == t; })) {
        if (how) *how = "path";
        return out;
    }
    if (collect([&](const UiItem& it) {  // the end of a path: "Inspector/Transform/Position" for "Transform/Position"
            const std::string p = lower(it.path);
            return p.size() > t.size() && p.compare(p.size() - t.size(), t.size(), t) == 0 && p[p.size() - t.size() - 1] == '/';
        })) {
        if (how) *how = "path suffix";
        return out;
    }
    if (collect([&](const UiItem& it) { return lower(it.displayLabel) == t; })) {
        if (how) *how = "label";
        return out;
    }
    return out;
}

int UiRecording::findWindow(const std::string& titleOrId) const {
    const std::string t = lower(titleOrId);
    for (size_t pass = 0; pass < 3; ++pass)
        for (size_t i = 0; i < windows.size(); ++i) {
            const UiWindow& w = windows[i];
            if (w.root >= 0) continue;
            const bool hit = pass == 0 ? lower(w.key) == t : pass == 1 ? lower(w.title) == t || lower(w.name) == t
                                                                        : lower(w.title).find(t) != std::string::npos;
            if (hit) return static_cast<int>(i);
        }
    return -1;
}

json UiRecording::itemJson(int index) const {
    const UiItem& it = items[static_cast<size_t>(index)];
    json j{{"path", it.path}, {"id", idText(it.id)}, {"type", it.type}, {"label", it.displayLabel},
           {"rect", {std::round(it.x), std::round(it.y), std::round(it.w), std::round(it.h)}}};
    if (!it.value.empty()) j["value"] = it.value;
    if (it.type == "checkbox" || it.type == "menuItem" || it.type == "selectable")
        if (it.status & ImGuiItemStatusFlags_Checkable) j["checked"] = (it.status & ImGuiItemStatusFlags_Checked) != 0;
    if (it.type == "radio") j["checked"] = it.text.rfind("(x)", 0) == 0;
    if (it.status & ImGuiItemStatusFlags_Openable) j["open"] = (it.status & ImGuiItemStatusFlags_Opened) != 0;
    if (it.disabled) j["disabled"] = true;
    if (it.clipped) j["clipped"] = true;
    if (it.id == hoveredId) j["hovered"] = true;
    if (it.id == activeId) j["active"] = true;
    if (it.type == "item" && !it.text.empty() && it.displayLabel != it.text) j["text"] = shorten(it.text, 120);
    return j;
}

json UiRecording::toJson(int window, int maxItems, int maxDepth, bool visibleOnly) const {
    json list = json::array();
    int budget = std::max(maxItems, 1);
    bool truncated = false;
    for (size_t wi = 0; wi < windows.size(); ++wi) {
        const UiWindow& w = windows[wi];
        if (w.root >= 0 || w.kind == "tooltip") continue;
        if (window >= 0 && static_cast<int>(wi) != window) continue;
        json jw{{"window", w.key}, {"title", w.title}, {"kind", w.kind},
                {"rect", {std::round(w.x), std::round(w.y), std::round(w.w), std::round(w.h)}}};
        if (w.focused) jw["focused"] = true;
        if (!w.onTop) jw["onTop"] = false, jw["hint"] = "a tab behind another one (or collapsed): its widgets are not drawn; editor_focus_window brings it to the front";
        if (!w.opener.empty()) jw["openedBy"] = w.opener;
        if (!w.text.empty() && (w.kind == "modal" || w.kind == "popup")) jw["text"] = w.text;
        json listed = json::array();
        std::vector<uint32_t> seen;
        for (int index : w.items) {
            const UiItem& it = this->items[static_cast<size_t>(index)];
            if (visibleOnly && it.clipped) continue;
            if (it.type == "item" && it.displayLabel.empty() && it.text.empty()) continue;  // a window's or a frame's own id
            int depth = 0;
            for (int p = it.parent; p >= 0 && depth < 32; p = this->items[static_cast<size_t>(p)].parent) ++depth;
            if (depth > maxDepth) continue;
            if (std::find(seen.begin(), seen.end(), it.id) != seen.end()) continue;
            seen.push_back(it.id);
            if (budget-- <= 0) {
                truncated = true;
                break;
            }
            listed.push_back(itemJson(index));
        }
        jw["items"] = std::move(listed);
        list.push_back(std::move(jw));
        if (truncated) break;
    }
    json out{{"frame", frame}, {"windows", std::move(list)}};
    if (truncated) out["truncated"] = "more items than maxItems: ask for one window (window = ...) or raise maxItems";
    return out;
}

}  // namespace me::editor

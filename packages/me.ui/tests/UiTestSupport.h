#pragma once
// What the UI tests share: text measured with fixed-size glyphs, a host that records what happened, and
// helpers for documents and input (no window, no ImGui).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/ui/UiExpression.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiModel.h"

namespace me::ui::testing {

using ojson = nlohmann::ordered_json;

inline bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }

// Every glyph is half the font size wide, lines are the font size high.
class TestResources final : public UiResources {
public:
    Vec2 measureText(AssetId, float size, std::string_view text, float wrapWidth) override {
        std::vector<std::string_view> lines;
        wrapLines(0, size, text, wrapWidth, lines);
        float w = 0;
        for (auto l : lines) w = std::max(w, size * 0.5f * static_cast<float>(l.size()));
        return {w, size * static_cast<float>(lines.size())};
    }
    void wrapLines(AssetId, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out) override {
        out.clear();
        if (wrapWidth <= 0) {
            UiResources::wrapLines(0, size, text, 0, out);
            return;
        }
        const size_t perLine = std::max<size_t>(1, static_cast<size_t>(wrapWidth / (size * 0.5f)));
        for (size_t i = 0; i < text.size(); i += perLine) out.push_back(text.substr(i, perLine));
        if (out.empty()) out.push_back({});
    }
    float lineHeight(AssetId, float size) override { return size; }
    std::shared_ptr<const DocumentDesc> document(AssetId id) override {
        auto it = docs.find(id);
        return it == docs.end() ? nullptr : it->second;
    }
    std::shared_ptr<const StyleSheetDesc> styleSheet(AssetId id) override {
        auto it = sheets.find(id);
        return it == sheets.end() ? nullptr : it->second;
    }
    std::map<AssetId, std::shared_ptr<const DocumentDesc>> docs;
    std::map<AssetId, std::shared_ptr<const StyleSheetDesc>> sheets;
    std::map<AssetId, Vec2> images;
    bool imageSize(AssetId id, Vec2& out) override {
        auto it = images.find(id);
        if (it == images.end()) return false;
        out = it->second;
        return true;
    }
};

struct Recorder final : UiHost {
    std::vector<std::string> log;
    void emit(UiInstance& ui, int node, const ActionDesc& a, ExpressionScope*) override {
        log.push_back("emit " + a.value + " from " + ui.node(node).desc.name);
    }
    void close(UiInstance&) override { log.push_back("close"); }
    void signal(UiInstance& ui, SignalKind kind, int node) override {
        static const char* names[] = {"click", "change", "submit", "cancel"};
        log.push_back(std::string(names[static_cast<int>(kind)]) + " " + (node >= 0 ? ui.node(node).desc.name : std::string("-")));
    }
    void pointer(UiInstance& ui, const UiPointerEvent& e) override {
        auto name = [&](int n) { return n >= 0 ? ui.node(n).desc.name : std::string("-"); };
        switch (e.kind) {
            case PointerKind::Enter: log.push_back("enter " + name(e.node)); break;
            case PointerKind::Exit: log.push_back("exit " + name(e.node)); break;
            case PointerKind::Down: log.push_back("down" + std::to_string(e.button) + " " + name(e.node)); break;
            case PointerKind::Up: log.push_back("up" + std::to_string(e.button) + " " + name(e.node) + " from " + name(e.pressed)); break;
        }
    }
    void link(UiInstance&, int, const std::string& l) override { log.push_back("link " + l); }
    bool has(const std::string& s) const { return std::find(log.begin(), log.end(), s) != log.end(); }
    int count(const std::string& s) const { return static_cast<int>(std::count(log.begin(), log.end(), s)); }
};

inline std::shared_ptr<DocumentDesc> parse(const char* json) {
    auto d = std::make_shared<DocumentDesc>();
    std::vector<std::string> warnings;
    if (!fromJson(ojson::parse(json), *d, &warnings)) return nullptr;
    for (const auto& w : warnings) std::printf("  warning: %s\n", w.c_str());
    return d;
}

inline Rect rectOf(const UiInstance& ui, const char* name) { return ui.node(ui.find(name)).rect; }

// A frame of input with the pointer at (x, y).
inline UiInputFrame at(float x, float y) {
    UiInputFrame f;
    f.hasPointer = true;
    f.pointer = {x, y};
    return f;
}

// A full click (press, then release) at the center of an element.
inline void clickOn(UiInstance& ui, const char* name) {
    const Vec2 c = rectOf(ui, name).center();
    UiInputFrame f = at(c.x, c.y);
    ui.processInput(f);
    f.pressed = f.down = true;
    ui.processInput(f);
    f.pressed = f.down = false;
    f.released = true;
    ui.processInput(f);
}

struct MapScope final : ExpressionScope {
    std::map<std::string, Value> values;
    bool lookup(std::string_view ref, Value& out) override {
        auto it = values.find(std::string(ref));
        if (it == values.end()) return false;
        out = it->second;
        return true;
    }
};

}  // namespace me::ui::testing

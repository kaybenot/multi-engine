#include "me/ui/UiModel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/core/Hash.h"

namespace me::ui {

using ojson = nlohmann::ordered_json;

namespace {

// ---------------------------------------------------------------- small helpers

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string assetToString(AssetId id) { return AssetDatabase::idToString(id); }
AssetId assetFromJson(const ojson& j) {
    if (j.is_string()) return AssetDatabase::idFromString(j.get<std::string>());
    if (j.is_number_unsigned()) return j.get<uint64_t>();
    return 0;
}

ojson vec2(Vec2 v) { return ojson::array({v.x, v.y}); }
bool readVec2(const ojson& j, Vec2& out) {
    if (j.is_number()) {
        out.x = out.y = j.get<float>();
        return true;
    }
    if (!j.is_array() || j.size() != 2 || !j[0].is_number() || !j[1].is_number()) return false;
    out = {j[0].get<float>(), j[1].get<float>()};
    return true;
}

ojson edges(const Edges& e) {
    if (e.left == e.top && e.top == e.right && e.right == e.bottom) return e.left;
    if (e.left == e.right && e.top == e.bottom) return ojson::array({e.left, e.top});
    return ojson::array({e.left, e.top, e.right, e.bottom});
}
bool readEdges(const ojson& j, Edges& out) {
    if (j.is_number()) {
        const float v = j.get<float>();
        out = {v, v, v, v};
        return true;
    }
    if (!j.is_array()) return false;
    for (const auto& v : j)
        if (!v.is_number()) return false;
    if (j.size() == 2) {
        out = {j[0].get<float>(), j[1].get<float>(), j[0].get<float>(), j[1].get<float>()};
        return true;
    }
    if (j.size() == 4) {
        out = {j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>()};
        return true;
    }
    return false;
}

ojson colorValue(const ColorValue& c) { return c.token.empty() ? ojson(colorToString(c.color)) : ojson("$" + c.token); }
bool readColorValue(const ojson& j, ColorValue& out) {
    if (!j.is_string()) return false;
    const std::string s = j.get<std::string>();
    if (!s.empty() && s[0] == '$') {
        out.token = s.substr(1);
        out.color = {};
        return !out.token.empty();
    }
    out.token.clear();
    return parseColor(s, out.color);
}

template <class E>
struct EnumName {
    E value;
    const char* name;
};

constexpr EnumName<Container> kContainers[] = {{Container::None, "none"}, {Container::Row, "row"}, {Container::Column, "column"},
                                               {Container::Grid, "grid"}, {Container::Wrap, "wrap"}};
constexpr EnumName<Align> kAligns[] = {{Align::Start, "start"}, {Align::Center, "center"}, {Align::End, "end"}, {Align::Stretch, "stretch"},
                                       {Align::Auto, "auto"}};
constexpr EnumName<Justify> kJustifies[] = {{Justify::Start, "start"}, {Justify::Center, "center"}, {Justify::End, "end"},
                                            {Justify::SpaceBetween, "spaceBetween"}, {Justify::SpaceAround, "spaceAround"}};
constexpr EnumName<ImageMode> kImageModes[] = {{ImageMode::Stretch, "stretch"}, {ImageMode::Sliced, "sliced"}, {ImageMode::Fit, "fit"},
                                               {ImageMode::Fill, "fill"}};
constexpr EnumName<ChartKind> kChartKinds[] = {{ChartKind::Line, "line"}, {ChartKind::Area, "area"}, {ChartKind::Bars, "bars"},
                                               {ChartKind::StackedBars, "stackedBars"}, {ChartKind::Histogram, "histogram"},
                                               {ChartKind::Sparkline, "sparkline"}};
constexpr EnumName<ChartRange> kChartRanges[] = {{ChartRange::Auto, "auto"}, {ChartRange::Fixed, "fixed"}, {ChartRange::AutoWithMin, "autoWithMin"}};
constexpr EnumName<TextAlign> kTextAligns[] = {{TextAlign::Left, "left"}, {TextAlign::Center, "center"}, {TextAlign::Right, "right"}};
constexpr EnumName<VerticalAlign> kVerticalAligns[] = {{VerticalAlign::Top, "top"}, {VerticalAlign::Middle, "middle"},
                                                       {VerticalAlign::Bottom, "bottom"}};

template <class E, size_t N>
const char* enumName(const EnumName<E> (&table)[N], E value) {
    for (const auto& e : table)
        if (e.value == value) return e.name;
    return table[0].name;
}
template <class E, size_t N>
bool readEnum(const EnumName<E> (&table)[N], const ojson& j, E& out) {
    if (!j.is_string()) return false;
    const std::string s = j.get<std::string>();
    for (const auto& e : table)
        if (s == e.name) {
            out = e.value;
            return true;
        }
    return false;
}

// Reads j[key] into value when it has the right type; otherwise records a warning.
struct Reader {
    std::vector<std::string>* warnings;
    std::string where;

    void warn(const std::string& what) const {
        if (warnings) warnings->push_back(where.empty() ? what : where + ": " + what);
    }
    template <class T>
    void get(const ojson& j, const char* key, T& value) const {
        auto it = j.find(key);
        if (it == j.end() || it->is_null()) return;
        try {
            value = it->get<T>();
        } catch (const nlohmann::json::exception&) {
            warn(std::string("bad value for \"") + key + "\"");
        }
    }
    template <class F>
    void with(const ojson& j, const char* key, F&& f) const {
        auto it = j.find(key);
        if (it == j.end() || it->is_null()) return;
        if (!f(*it)) warn(std::string("bad value for \"") + key + "\"");
    }
};

std::string argValue(const ojson& v) {
    if (v.is_string()) return v.get<std::string>();
    return v.dump();
}

ojson argsToJson(const std::vector<std::pair<std::string, std::string>>& args) {
    ojson o = ojson::object();
    for (const auto& [k, v] : args) o[k] = v;
    return o;
}
std::vector<std::pair<std::string, std::string>> argsFromJson(const ojson& j) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!j.is_object()) return out;
    for (auto it = j.begin(); it != j.end(); ++it) out.emplace_back(it.key(), argValue(it.value()));
    return out;
}

// ---------------------------------------------------------------- styles

void writeProps(const StyleProps& s, ojson& o) {
    if (s.background) o["background"] = colorValue(*s.background);
    if (s.borderColor) o["borderColor"] = colorValue(*s.borderColor);
    if (s.borderWidth) o["borderWidth"] = *s.borderWidth;
    if (s.radius) o["radius"] = *s.radius;
    if (s.color) o["color"] = colorValue(*s.color);
    if (s.font) o["font"] = assetToString(*s.font);
    if (s.boldFont) o["boldFont"] = assetToString(*s.boldFont);
    if (s.italicFont) o["italicFont"] = assetToString(*s.italicFont);
    if (s.fontSize) o["fontSize"] = *s.fontSize;
    if (s.lineSpacing) o["lineSpacing"] = *s.lineSpacing;
    if (s.textAlign) o["textAlign"] = enumName(kTextAligns, *s.textAlign);
    if (s.verticalAlign) o["verticalAlign"] = enumName(kVerticalAligns, *s.verticalAlign);
    if (s.wrap) o["wrap"] = *s.wrap;
    if (s.opacity) o["opacity"] = *s.opacity;
    if (s.image) o["image"] = assetToString(*s.image);
    if (s.imageMode) o["imageMode"] = enumName(kImageModes, *s.imageMode);
    if (s.slice) o["slice"] = edges(*s.slice);
    if (s.tint) o["tint"] = colorValue(*s.tint);
    if (s.fillColor) o["fillColor"] = colorValue(*s.fillColor);
    if (s.handleColor) o["handleColor"] = colorValue(*s.handleColor);
    if (s.shadowColor) o["shadowColor"] = colorValue(*s.shadowColor);
    if (s.shadowSize) o["shadowSize"] = *s.shadowSize;
    if (s.shadowOffset) o["shadowOffset"] = vec2(*s.shadowOffset);
    if (s.transition) o["transition"] = *s.transition;
}

void readProps(const ojson& j, StyleProps& s, const Reader& r) {
    auto color = [&](const char* key, std::optional<ColorValue>& out) {
        r.with(j, key, [&](const ojson& v) {
            ColorValue c;
            if (!readColorValue(v, c)) return false;
            out = c;
            return true;
        });
    };
    auto number = [&](const char* key, std::optional<float>& out) {
        r.with(j, key, [&](const ojson& v) {
            if (!v.is_number()) return false;
            out = v.get<float>();
            return true;
        });
    };
    auto asset = [&](const char* key, std::optional<AssetId>& out) {
        r.with(j, key, [&](const ojson& v) {
            if (!v.is_string() && !v.is_number_unsigned()) return false;
            out = assetFromJson(v);
            return true;
        });
    };
    color("background", s.background);
    color("borderColor", s.borderColor);
    number("borderWidth", s.borderWidth);
    number("radius", s.radius);
    color("color", s.color);
    asset("font", s.font);
    asset("boldFont", s.boldFont);
    asset("italicFont", s.italicFont);
    number("fontSize", s.fontSize);
    number("lineSpacing", s.lineSpacing);
    r.with(j, "textAlign", [&](const ojson& v) {
        TextAlign a;
        if (!readEnum(kTextAligns, v, a)) return false;
        s.textAlign = a;
        return true;
    });
    r.with(j, "verticalAlign", [&](const ojson& v) {
        VerticalAlign a;
        if (!readEnum(kVerticalAligns, v, a)) return false;
        s.verticalAlign = a;
        return true;
    });
    r.with(j, "wrap", [&](const ojson& v) {
        if (!v.is_boolean()) return false;
        s.wrap = v.get<bool>();
        return true;
    });
    number("opacity", s.opacity);
    asset("image", s.image);
    r.with(j, "imageMode", [&](const ojson& v) {
        ImageMode m;
        if (!readEnum(kImageModes, v, m)) return false;
        s.imageMode = m;
        return true;
    });
    r.with(j, "slice", [&](const ojson& v) {
        Edges e;
        if (!readEdges(v, e)) return false;
        s.slice = e;
        return true;
    });
    color("tint", s.tint);
    color("fillColor", s.fillColor);
    color("handleColor", s.handleColor);
    color("shadowColor", s.shadowColor);
    number("shadowSize", s.shadowSize);
    r.with(j, "shadowOffset", [&](const ojson& v) {
        Vec2 o;
        if (!readVec2(v, o)) return false;
        s.shadowOffset = o;
        return true;
    });
    number("transition", s.transition);
}

ojson ruleToJson(const StyleRule& rule) {
    ojson o = ojson::object();
    writeProps(rule.normal, o);
    const std::pair<const char*, const StyleProps*> states[] = {{"hover", &rule.hover},       {"pressed", &rule.pressed},
                                                                {"focused", &rule.focused},   {"disabled", &rule.disabled},
                                                                {"selected", &rule.selected}};
    for (const auto& [name, props] : states) {
        if (props->empty()) continue;
        ojson s = ojson::object();
        writeProps(*props, s);
        o[name] = std::move(s);
    }
    return o;
}

void ruleFromJson(const ojson& j, StyleRule& rule, const Reader& r) {
    if (!j.is_object()) {
        r.warn("a style must be an object");
        return;
    }
    readProps(j, rule.normal, r);
    for (const char* state : {"hover", "pressed", "focused", "disabled", "selected"}) {
        auto it = j.find(state);
        if (it == j.end()) continue;
        if (!it->is_object()) {
            r.warn(std::string("\"") + state + "\" must be an object");
            continue;
        }
        Reader sub{r.warnings, r.where + "." + state};
        readProps(*it, *rule.forState(state), sub);
    }
}

ojson classesToJson(const std::vector<StyleClass>& classes) {
    ojson o = ojson::object();
    for (const StyleClass& c : classes) o[c.name] = ruleToJson(c.rule);
    return o;
}
void classesFromJson(const ojson& j, std::vector<StyleClass>& out, const Reader& r) {
    if (!j.is_object()) return;
    for (auto it = j.begin(); it != j.end(); ++it) {
        StyleClass c;
        c.name = it.key();
        ruleFromJson(it.value(), c.rule, Reader{r.warnings, "class " + c.name});
        out.push_back(std::move(c));
    }
}

ojson iconsToJson(const std::vector<std::pair<std::string, AssetId>>& icons) {
    ojson o = ojson::object();
    for (const auto& [name, id] : icons) o[name] = assetToString(id);
    return o;
}
void iconsFromJson(const ojson& j, std::vector<std::pair<std::string, AssetId>>& out, const Reader& r) {
    if (!j.is_object()) {
        r.warn("\"icons\" must be an object: {\"name\": \"<texture id>\"}");
        return;
    }
    for (auto it = j.begin(); it != j.end(); ++it)
        if (AssetId id = assetFromJson(it.value())) out.emplace_back(it.key(), id);
        else r.warn("icon " + it.key() + ": not a texture id");
}

ojson tokensToJson(const std::vector<std::pair<std::string, Color>>& tokens) {
    ojson o = ojson::object();
    for (const auto& [k, c] : tokens) o[k] = colorToString(c);
    return o;
}
void tokensFromJson(const ojson& j, std::vector<std::pair<std::string, Color>>& out, const Reader& r) {
    if (!j.is_object()) return;
    for (auto it = j.begin(); it != j.end(); ++it) {
        Color c;
        if (it.value().is_string() && parseColor(it.value().get<std::string>(), c)) out.emplace_back(it.key(), c);
        else r.warn("token " + it.key() + ": not a color");
    }
}

// ---------------------------------------------------------------- actions

ojson chartToJson(const ChartDesc& c) {
    const ChartDesc d;
    ojson o = ojson::object();
    o["kind"] = enumName(kChartKinds, c.kind);
    if (!c.series.empty()) {
        ojson list = ojson::array();
        for (const ChartSeriesDesc& s : c.series) {
            ojson x = ojson::object();
            x["name"] = s.name;
            if (!s.source.empty()) x["source"] = s.source;
            if (!s.color.token.empty() || s.color.color.a > 0) x["color"] = colorValue(s.color);
            list.push_back(std::move(x));
        }
        o["series"] = std::move(list);
    }
    if (c.range != d.range) o["range"] = enumName(kChartRanges, c.range);
    if (c.min != d.min) o["min"] = c.min;
    if (c.max != d.max) o["max"] = c.max;
    if (!c.thresholds.empty()) {
        ojson list = ojson::array();
        for (const ChartThresholdDesc& t : c.thresholds) {
            ojson x = ojson::object();
            x["value"] = t.value;
            if (!t.color.token.empty() || t.color.color.a > 0) x["color"] = colorValue(t.color);
            if (!t.label.empty()) x["label"] = t.label;
            list.push_back(std::move(x));
        }
        o["thresholds"] = std::move(list);
    }
    if (c.colorByThreshold) o["colorByThreshold"] = true;
    if (c.window != d.window) o["window"] = c.window;
    if (c.bins != d.bins) o["bins"] = c.bins;
    if (c.grid != d.grid) o["grid"] = c.grid;
    if (c.axisLabels != d.axisLabels) o["axisLabels"] = c.axisLabels;
    if (c.legend != d.legend) o["legend"] = c.legend;
    if (c.hoverValue != d.hoverValue) o["hoverValue"] = c.hoverValue;
    if (!c.unit.empty()) o["unit"] = c.unit;
    if (c.lineWidth != d.lineWidth) o["lineWidth"] = c.lineWidth;
    return o;
}

void chartFromJson(const ojson& j, ChartDesc& c, const Reader& r) {
    if (!j.is_object()) {
        r.warn("\"chart\" must be an object");
        return;
    }
    r.with(j, "kind", [&](const ojson& v) { return readEnum(kChartKinds, v, c.kind); });
    if (auto it = j.find("series"); it != j.end() && it->is_array()) {
        for (const auto& x : *it) {
            if (!x.is_object()) continue;
            ChartSeriesDesc s;
            r.get(x, "name", s.name);
            r.get(x, "source", s.source);
            r.with(x, "color", [&](const ojson& v) { return readColorValue(v, s.color); });
            if (s.name.empty()) s.name = s.source;
            c.series.push_back(std::move(s));
        }
    }
    r.with(j, "range", [&](const ojson& v) { return readEnum(kChartRanges, v, c.range); });
    r.get(j, "min", c.min);
    r.get(j, "max", c.max);
    if (auto it = j.find("thresholds"); it != j.end() && it->is_array()) {
        for (const auto& x : *it) {
            if (!x.is_object()) continue;
            ChartThresholdDesc t;
            r.get(x, "value", t.value);
            r.with(x, "color", [&](const ojson& v) { return readColorValue(v, t.color); });
            r.get(x, "label", t.label);
            c.thresholds.push_back(std::move(t));
        }
    }
    r.get(j, "colorByThreshold", c.colorByThreshold);
    r.get(j, "window", c.window);
    c.window = std::clamp(c.window, 2, 1024);
    r.get(j, "bins", c.bins);
    c.bins = std::clamp(c.bins, 1, 256);
    r.get(j, "grid", c.grid);
    r.get(j, "axisLabels", c.axisLabels);
    r.get(j, "legend", c.legend);
    r.get(j, "hoverValue", c.hoverValue);
    r.get(j, "unit", c.unit);
    r.get(j, "lineWidth", c.lineWidth);
}

ojson actionToJson(const ActionDesc& a) {
    ojson o = ojson::object();
    o["do"] = actionKindName(a.kind);
    switch (a.kind) {
        case ActionKind::Emit:
            o["event"] = a.value;
            if (!a.args.empty()) o["args"] = argsToJson(a.args);
            break;
        case ActionKind::Show:
        case ActionKind::Hide:
        case ActionKind::Toggle:
        case ActionKind::Focus:
            if (!a.target.empty()) o["target"] = a.target;
            break;
        case ActionKind::AddClass:
        case ActionKind::RemoveClass:
        case ActionKind::ToggleClass:
        case ActionKind::Flash:
            if (!a.target.empty()) o["target"] = a.target;
            o["class"] = a.value;
            if (a.kind == ActionKind::Flash) o["seconds"] = a.seconds;
            break;
        case ActionKind::SetText:
            if (!a.target.empty()) o["target"] = a.target;
            o["text"] = a.value;
            break;
        case ActionKind::SetVar:
            o["name"] = a.target;
            o["value"] = a.value;
            break;
        case ActionKind::Close:
        case ActionKind::Count: break;
    }
    return o;
}

bool actionFromJson(const ojson& j, ActionDesc& a, const Reader& r) {
    if (!j.is_object() || !j.contains("do") || !j["do"].is_string() || !parseActionKind(j["do"].get<std::string>(), a.kind)) {
        r.warn("an action needs \"do\": emit, show, hide, toggle, addClass, removeClass, toggleClass, flash, setText, setVar, focus or close");
        return false;
    }
    r.get(j, "target", a.target);
    switch (a.kind) {
        case ActionKind::Emit:
            r.get(j, "event", a.value);
            if (auto it = j.find("args"); it != j.end()) a.args = argsFromJson(*it);
            break;
        case ActionKind::AddClass:
        case ActionKind::RemoveClass:
        case ActionKind::ToggleClass:
        case ActionKind::Flash:
            r.get(j, "class", a.value);
            r.get(j, "seconds", a.seconds);
            break;
        case ActionKind::SetText: r.get(j, "text", a.value); break;
        case ActionKind::SetVar:
            r.get(j, "name", a.target);
            if (auto it = j.find("value"); it != j.end()) a.value = argValue(*it);
            break;
        default: break;
    }
    return true;
}

ojson actionsToJson(const std::vector<ActionDesc>& list) {
    ojson a = ojson::array();
    for (const ActionDesc& x : list) a.push_back(actionToJson(x));
    return a;
}
void actionsFromJson(const ojson& j, std::vector<ActionDesc>& out, const Reader& r) {
    if (!j.is_array()) {
        r.warn("actions must be a list");
        return;
    }
    for (const auto& item : j) {
        ActionDesc a;
        if (actionFromJson(item, a, r)) out.push_back(std::move(a));
    }
}

// ---------------------------------------------------------------- layout

ojson layoutToJson(const LayoutDesc& l) {
    const LayoutDesc d;
    ojson o = ojson::object();
    if (l.anchorMin != d.anchorMin) o["anchorMin"] = vec2(l.anchorMin);
    if (l.anchorMax != d.anchorMax) o["anchorMax"] = vec2(l.anchorMax);
    if (l.pivot != d.pivot) o["pivot"] = vec2(l.pivot);
    if (l.position != d.position) o["position"] = vec2(l.position);
    if (l.size != d.size || l.widthMode != d.widthMode || l.heightMode != d.heightMode) {
        o["size"] = ojson::array({l.widthMode == SizeMode::Auto ? ojson("auto") : ojson(l.size.x),
                                  l.heightMode == SizeMode::Auto ? ojson("auto") : ojson(l.size.y)});
    }
    if (l.minSize != d.minSize) o["minSize"] = vec2(l.minSize);
    if (l.maxSize != d.maxSize) o["maxSize"] = vec2(l.maxSize);
    if (l.aspect != d.aspect) o["aspect"] = l.aspect;
    if (l.margin != d.margin) o["margin"] = edges(l.margin);
    if (l.padding != d.padding) o["padding"] = edges(l.padding);
    if (l.container != d.container) o["container"] = enumName(kContainers, l.container);
    if (l.gap != d.gap) o["gap"] = l.gap;
    if (l.align != d.align) o["align"] = enumName(kAligns, l.align);
    if (l.justify != d.justify) o["justify"] = enumName(kJustifies, l.justify);
    if (l.columns != d.columns) o["columns"] = l.columns;
    if (l.cellSize != d.cellSize) o["cellSize"] = vec2(l.cellSize);
    if (l.grow != d.grow) o["grow"] = l.grow;
    if (l.alignSelf != d.alignSelf) o["alignSelf"] = enumName(kAligns, l.alignSelf);
    if (l.ignoreLayout) o["ignoreLayout"] = true;
    if (l.clip) o["clip"] = true;
    return o;
}

void layoutFromJson(const ojson& j, LayoutDesc& l, const Reader& r) {
    if (!j.is_object()) return;
    auto v2 = [&](const char* key, Vec2& out) { r.with(j, key, [&](const ojson& v) { return readVec2(v, out); }); };
    auto ed = [&](const char* key, Edges& out) { r.with(j, key, [&](const ojson& v) { return readEdges(v, out); }); };
    v2("anchorMin", l.anchorMin);
    v2("anchorMax", l.anchorMax);
    v2("pivot", l.pivot);
    v2("position", l.position);
    r.with(j, "size", [&](const ojson& v) {
        if (!v.is_array() || v.size() != 2) return false;
        for (int i = 0; i < 2; ++i) {
            SizeMode& mode = i == 0 ? l.widthMode : l.heightMode;
            float& value = i == 0 ? l.size.x : l.size.y;
            if (v[i].is_string() && v[i].get<std::string>() == "auto") mode = SizeMode::Auto;
            else if (v[i].is_number()) {
                mode = SizeMode::Fixed;
                value = v[i].get<float>();
            } else
                return false;
        }
        return true;
    });
    v2("minSize", l.minSize);
    v2("maxSize", l.maxSize);
    r.get(j, "aspect", l.aspect);
    ed("margin", l.margin);
    ed("padding", l.padding);
    r.with(j, "container", [&](const ojson& v) { return readEnum(kContainers, v, l.container); });
    r.get(j, "gap", l.gap);
    r.with(j, "align", [&](const ojson& v) { return readEnum(kAligns, v, l.align); });
    r.with(j, "justify", [&](const ojson& v) { return readEnum(kJustifies, v, l.justify); });
    r.get(j, "columns", l.columns);
    v2("cellSize", l.cellSize);
    r.get(j, "grow", l.grow);
    r.with(j, "alignSelf", [&](const ojson& v) { return readEnum(kAligns, v, l.alignSelf); });
    r.get(j, "ignoreLayout", l.ignoreLayout);
    r.get(j, "clip", l.clip);
    l.columns = std::max(1, l.columns);
}

const ElementDesc* findIn(const ElementDesc& e, std::string_view name) {
    if (e.name == name) return &e;
    for (const ElementDesc& c : e.children)
        if (const ElementDesc* f = findIn(c, name)) return f;
    return nullptr;
}

bool readFile(const std::filesystem::path& file, ojson& out, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    out = ojson::parse(text, nullptr, false, true);
    if (out.is_discarded() || !out.is_object()) {
        if (error) *error = file.string() + ": not a valid JSON object";
        return false;
    }
    return true;
}

bool writeFile(const std::filesystem::path& file, const ojson& j, std::string* error) {
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    const std::string text = j.dump(2) + "\n";
    const std::filesystem::path tmp = file.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + file.string();
            return false;
        }
        out << text;
        if (!out) {
            if (error) *error = "cannot write " + file.string();
            return false;
        }
    }
    std::filesystem::rename(tmp, file, ec);  // whole or nothing (a crash never leaves half a file)
    if (ec) {
        std::filesystem::remove(file, ec);
        std::filesystem::rename(tmp, file, ec);
    }
    if (ec && error) *error = "cannot write " + file.string() + ": " + ec.message();
    return !ec;
}

}  // namespace

// ============================================================================ colors

bool parseColor(std::string_view text, Color& out) {
    if (text.empty() || text[0] != '#') return false;
    text.remove_prefix(1);
    int v[8];
    for (size_t i = 0; i < text.size(); ++i)
        if (i >= 8 || (v[i] = hexDigit(text[i])) < 0) return false;
    auto byte = [&](int i) { return static_cast<float>(v[i] * 16 + v[i + 1]) / 255.0f; };
    switch (text.size()) {
        case 3: out = {v[0] * 17 / 255.0f, v[1] * 17 / 255.0f, v[2] * 17 / 255.0f, 1.0f}; return true;
        case 4: out = {v[0] * 17 / 255.0f, v[1] * 17 / 255.0f, v[2] * 17 / 255.0f, v[3] * 17 / 255.0f}; return true;
        case 6: out = {byte(0), byte(2), byte(4), 1.0f}; return true;
        case 8: out = {byte(0), byte(2), byte(4), byte(6)}; return true;
        default: return false;
    }
}

std::string colorToString(const Color& c) {
    auto b = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    char s[16];
    if (b(c.a) == 255) std::snprintf(s, sizeof(s), "#%02x%02x%02x", b(c.r), b(c.g), b(c.b));
    else std::snprintf(s, sizeof(s), "#%02x%02x%02x%02x", b(c.r), b(c.g), b(c.b), b(c.a));
    return s;
}

Color lerp(const Color& a, const Color& b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

// ============================================================================ names

namespace {
constexpr const char* kTypeNames[] = {"Panel",      "Text",       "Image",    "Button",   "Toggle", "Slider",
                                      "ProgressBar", "InputField", "ScrollView", "Dropdown", "Template", "Spacer", "Chart"};
static_assert(std::size(kTypeNames) == static_cast<size_t>(ElementType::Count));
constexpr const char* kActionNames[] = {"emit",        "show",  "hide",    "toggle", "addClass", "removeClass",
                                        "toggleClass", "flash", "setText", "setVar", "focus",    "close"};
static_assert(std::size(kActionNames) == static_cast<size_t>(ActionKind::Count));
}  // namespace

const char* elementTypeName(ElementType type) {
    const auto i = static_cast<size_t>(type);
    return i < std::size(kTypeNames) ? kTypeNames[i] : "Panel";
}

bool parseElementType(std::string_view name, ElementType& out) {
    for (size_t i = 0; i < std::size(kTypeNames); ++i)
        if (name == kTypeNames[i]) {
            out = static_cast<ElementType>(i);
            return true;
        }
    return false;
}

const char* actionKindName(ActionKind kind) {
    const auto i = static_cast<size_t>(kind);
    return i < std::size(kActionNames) ? kActionNames[i] : "emit";
}

const char* chartKindName(ChartKind kind) { return enumName(kChartKinds, kind); }
bool parseChartKind(std::string_view name, ChartKind& out) {
    for (const auto& e : kChartKinds)
        if (name == e.name) {
            out = e.value;
            return true;
        }
    return false;
}

bool parseActionKind(std::string_view name, ActionKind& out) {
    for (size_t i = 0; i < std::size(kActionNames); ++i)
        if (name == kActionNames[i]) {
            out = static_cast<ActionKind>(i);
            return true;
        }
    return false;
}

uint32_t elementHash(std::string_view name) { return name.empty() ? 0 : fnv1a32(name); }

// ============================================================================ styles

void StyleProps::overlay(const StyleProps& o) {
    auto take = [](auto& dst, const auto& src) {
        if (src) dst = src;
    };
    take(background, o.background);
    take(borderColor, o.borderColor);
    take(borderWidth, o.borderWidth);
    take(radius, o.radius);
    take(color, o.color);
    take(font, o.font);
    take(boldFont, o.boldFont);
    take(italicFont, o.italicFont);
    take(fontSize, o.fontSize);
    take(lineSpacing, o.lineSpacing);
    take(textAlign, o.textAlign);
    take(verticalAlign, o.verticalAlign);
    take(wrap, o.wrap);
    take(opacity, o.opacity);
    take(image, o.image);
    take(imageMode, o.imageMode);
    take(slice, o.slice);
    take(tint, o.tint);
    take(fillColor, o.fillColor);
    take(handleColor, o.handleColor);
    take(shadowColor, o.shadowColor);
    take(shadowSize, o.shadowSize);
    take(shadowOffset, o.shadowOffset);
    take(transition, o.transition);
}

StyleProps StyleRule::resolve(uint32_t state) const {
    StyleProps p = normal;
    if (state & kStateHover) p.overlay(hover);
    if (state & kStateFocused) p.overlay(focused);
    if (state & kStateSelected) p.overlay(selected);
    if (state & kStatePressed) p.overlay(pressed);
    if (state & kStateDisabled) p.overlay(disabled);
    return p;
}

StyleProps* StyleRule::forState(std::string_view state) {
    if (state == "normal") return &normal;
    if (state == "hover") return &hover;
    if (state == "pressed") return &pressed;
    if (state == "focused") return &focused;
    if (state == "disabled") return &disabled;
    if (state == "selected") return &selected;
    return nullptr;
}

float ScalerDesc::factor(float viewWidth, float viewHeight) const {
    if (mode == Mode::ConstantSize) return std::max(scale, 0.01f);
    if (reference.x <= 0.0f || reference.y <= 0.0f || viewWidth <= 0.0f || viewHeight <= 0.0f) return 1.0f;
    // match width or height: a weighted average in log space, so 0.5 treats
    // "twice as wide" and "half as high" symmetrically
    const float w = std::log2(viewWidth / reference.x);
    const float h = std::log2(viewHeight / reference.y);
    const float m = std::clamp(match, 0.0f, 1.0f);
    return std::exp2(w + (h - w) * m);
}

namespace {
StyleRule makeBuiltin(ElementType t) {
    StyleRule r;
    auto c = [](const char* hex) {
        ColorValue v;
        parseColor(hex, v.color);
        return v;
    };
    StyleProps& n = r.normal;
    switch (t) {
        case ElementType::Text:
            n.color = c("#ffffff");
            n.fontSize = 24.0f;
            n.textAlign = TextAlign::Left;
            n.verticalAlign = VerticalAlign::Middle;
            n.wrap = true;
            break;
        case ElementType::Image:
            n.tint = c("#ffffff");
            n.imageMode = ImageMode::Stretch;
            break;
        case ElementType::Button:
        case ElementType::Dropdown:
            n.background = c("#2b3240");
            n.radius = 6.0f;
            n.color = c("#ffffff");
            n.fontSize = 24.0f;
            n.textAlign = t == ElementType::Button ? TextAlign::Center : TextAlign::Left;
            n.verticalAlign = VerticalAlign::Middle;
            n.wrap = false;
            n.transition = 0.08f;
            r.hover.background = c("#38424f");
            r.pressed.background = c("#20262f");
            r.selected.background = c("#38424f");
            r.focused.borderColor = c("#4a90e2");
            r.focused.borderWidth = 2.0f;
            r.disabled.opacity = 0.45f;
            break;
        case ElementType::Toggle:
            n.background = c("#2b3240");
            n.fillColor = c("#4a90e2");
            n.color = c("#ffffff");
            n.fontSize = 22.0f;
            n.radius = 4.0f;
            n.verticalAlign = VerticalAlign::Middle;
            n.wrap = false;
            n.transition = 0.08f;
            r.hover.background = c("#38424f");
            r.focused.borderColor = c("#4a90e2");
            r.focused.borderWidth = 2.0f;
            r.disabled.opacity = 0.45f;
            break;
        case ElementType::Slider:
            n.background = c("#2b3240");
            n.fillColor = c("#4a90e2");
            n.handleColor = c("#dfe5ee");
            n.radius = 4.0f;
            n.transition = 0.08f;
            r.hover.handleColor = c("#ffffff");
            r.focused.borderColor = c("#4a90e2");
            r.focused.borderWidth = 2.0f;
            r.disabled.opacity = 0.45f;
            break;
        case ElementType::ProgressBar:
            n.background = c("#1f242d");
            n.fillColor = c("#4a90e2");
            n.radius = 4.0f;
            n.color = c("#ffffff");
            n.fontSize = 18.0f;
            n.textAlign = TextAlign::Center;
            n.verticalAlign = VerticalAlign::Middle;
            n.wrap = false;
            break;
        case ElementType::InputField:
            n.background = c("#171b22");
            n.borderColor = c("#3a4250");
            n.borderWidth = 1.0f;
            n.radius = 4.0f;
            n.color = c("#ffffff");
            n.fontSize = 22.0f;
            n.textAlign = TextAlign::Left;
            n.verticalAlign = VerticalAlign::Middle;
            n.wrap = false;
            n.transition = 0.08f;
            r.hover.borderColor = c("#4f5868");
            r.focused.borderColor = c("#4a90e2");
            r.disabled.opacity = 0.45f;
            break;
        case ElementType::ScrollView: n.handleColor = c("#ffffff55"); break;
        case ElementType::Chart:  // the plot's background, the grid (borderColor), labels (color), the first series (fillColor)
            n.background = c("#10131acc");
            n.borderColor = c("#ffffff22");
            n.color = c("#c8ced8");
            n.fillColor = c("#4a90e2");
            n.fontSize = 14.0f;
            n.radius = 4.0f;
            break;
        default: break;
    }
    return r;
}
}  // namespace

const StyleRule& builtinTypeStyle(ElementType type) {
    static const auto table = [] {
        std::vector<StyleRule> t;
        for (size_t i = 0; i < static_cast<size_t>(ElementType::Count); ++i) t.push_back(makeBuiltin(static_cast<ElementType>(i)));
        return t;
    }();
    const auto i = static_cast<size_t>(type);
    return i < table.size() ? table[i] : table[0];
}

// ============================================================================ elements

ElementDesc ElementDesc::make(ElementType type, std::string name) {
    ElementDesc e;
    e.type = type;
    e.name = std::move(name);
    LayoutDesc& l = e.layout;
    switch (type) {
        case ElementType::Panel: {
            l.size = {400, 300};
            ColorValue bg;
            parseColor("#1b1f27e6", bg.color);
            e.style.normal.background = bg;
            e.style.normal.radius = 8.0f;
            break;
        }
        case ElementType::Text:
            l.size = {300, 40};
            l.heightMode = SizeMode::Auto;
            e.text = "Text";
            break;
        case ElementType::Image: l.size = {128, 128}; break;
        case ElementType::Button:
            l.size = {240, 64};
            l.padding = {16, 8, 16, 8};
            e.text = "Button";
            break;
        case ElementType::Toggle:
            l.size = {240, 40};
            e.text = "Toggle";
            break;
        case ElementType::Slider: l.size = {300, 32}; break;
        case ElementType::ProgressBar:
            l.size = {300, 24};
            e.value = 0.5f;
            break;
        case ElementType::InputField:
            l.size = {320, 48};
            l.padding = {12, 0, 12, 0};
            e.placeholder = "Type here...";
            break;
        case ElementType::ScrollView:
            l.size = {400, 300};
            l.container = Container::Column;
            l.gap = 8.0f;
            l.padding = {8, 8, 8, 8};
            l.align = Align::Stretch;
            break;
        case ElementType::Dropdown:
            l.size = {260, 48};
            l.padding = {12, 0, 12, 0};
            e.options = {"Option A", "Option B", "Option C"};
            break;
        case ElementType::Template: l.size = {200, 100}; break;
        case ElementType::Spacer:
            l.size = {16, 16};
            l.grow = 1.0f;
            break;
        case ElementType::Chart:
            l.size = {420, 160};
            l.padding = {6, 6, 6, 6};
            e.chart.kind = ChartKind::Bars;
            e.chart.series.push_back({"Frame time", "Frame time", {}});
            e.chart.range = ChartRange::AutoWithMin;
            e.chart.max = 33.3f;
            e.chart.thresholds = {{16.7f, {}, "60 FPS"}, {33.3f, {}, "30 FPS"}};
            e.chart.colorByThreshold = true;
            break;
        default: break;
    }
    return e;
}

DocumentDesc DocumentDesc::make() {
    DocumentDesc d;
    d.root.type = ElementType::Panel;
    d.root.name = "Root";
    d.root.layout.anchorMin = {0, 0};
    d.root.layout.anchorMax = {1, 1};
    d.root.layout.size = {0, 0};
    d.root.ignorePointer = true;  // an empty root never blocks the game's mouse
    return d;
}

const ElementDesc* DocumentDesc::find(std::string_view name) const { return findIn(root, name); }

// ============================================================================ JSON

ojson toJson(const StyleProps& style) {
    ojson o = ojson::object();
    writeProps(style, o);
    return o;
}

bool fromJson(const ojson& j, StyleProps& out, std::vector<std::string>* warnings) {
    if (!j.is_object()) return false;
    readProps(j, out, Reader{warnings, ""});
    return true;
}

ojson toJson(const ElementDesc& e) {
    const ElementDesc d = ElementDesc{};
    ojson o = ojson::object();
    o["type"] = elementTypeName(e.type);
    if (!e.name.empty()) o["name"] = e.name;
    if (!e.classes.empty()) o["classes"] = e.classes;
    if (ojson l = layoutToJson(e.layout); !l.empty()) o["layout"] = std::move(l);
    if (!e.style.empty()) o["style"] = ruleToJson(e.style);
    if (!e.text.empty()) o["text"] = e.text;
    if (!e.placeholder.empty()) o["placeholder"] = e.placeholder;
    if (e.password) o["password"] = true;
    if (e.multiline) o["multiline"] = true;
    if (e.maxLength != 0) o["maxLength"] = e.maxLength;
    if (e.value != d.value) o["value"] = e.value;
    if (e.min != d.min) o["min"] = e.min;
    if (e.max != d.max) o["max"] = e.max;
    if (e.step != d.step) o["step"] = e.step;
    if (e.checked) o["checked"] = true;
    if (!e.options.empty()) o["options"] = e.options;
    if (e.richText) o["richText"] = true;
    if (e.scrollHorizontal != d.scrollHorizontal) o["scrollHorizontal"] = e.scrollHorizontal;
    if (e.scrollVertical != d.scrollVertical) o["scrollVertical"] = e.scrollVertical;
    if (e.templateDocument) o["template"] = assetToString(e.templateDocument);
    if (e.type == ElementType::Chart) o["chart"] = chartToJson(e.chart);
    if (!e.visible) o["visible"] = false;
    if (!e.interactable) o["interactable"] = false;
    if (e.ignorePointer) o["ignorePointer"] = true;
    if (!e.bind.empty()) {
        ojson b = ojson::object();
        if (!e.bind.text.empty()) b["text"] = e.bind.text;
        if (!e.bind.value.empty()) b["value"] = e.bind.value;
        if (!e.bind.visible.empty()) b["visible"] = e.bind.visible;
        if (!e.bind.enabled.empty()) b["enabled"] = e.bind.enabled;
        if (!e.bind.checked.empty()) b["checked"] = e.bind.checked;
        if (!e.bind.classIf.empty()) b["classIf"] = argsToJson(e.bind.classIf);
        o["bind"] = std::move(b);
    }
    if (!e.onClick.empty() || !e.onChange.empty() || !e.onSubmit.empty()) {
        ojson on = ojson::object();
        if (!e.onClick.empty()) on["click"] = actionsToJson(e.onClick);
        if (!e.onChange.empty()) on["change"] = actionsToJson(e.onChange);
        if (!e.onSubmit.empty()) on["submit"] = actionsToJson(e.onSubmit);
        o["on"] = std::move(on);
    }
    if (!e.reactions.empty()) {
        ojson list = ojson::array();
        for (const ReactionDesc& r : e.reactions) {
            ojson x = ojson::object();
            x["event"] = r.event;
            if (!r.where.empty()) x["where"] = argsToJson(r.where);
            x["do"] = actionsToJson(r.actions);
            list.push_back(std::move(x));
        }
        o["react"] = std::move(list);
    }
    if (!e.navUp.empty() || !e.navDown.empty() || !e.navLeft.empty() || !e.navRight.empty()) {
        ojson n = ojson::object();
        if (!e.navUp.empty()) n["up"] = e.navUp;
        if (!e.navDown.empty()) n["down"] = e.navDown;
        if (!e.navLeft.empty()) n["left"] = e.navLeft;
        if (!e.navRight.empty()) n["right"] = e.navRight;
        o["nav"] = std::move(n);
    }
    if (!e.children.empty()) {
        ojson children = ojson::array();
        for (const ElementDesc& c : e.children) children.push_back(toJson(c));
        o["children"] = std::move(children);
    }
    return o;
}

bool fromJson(const ojson& j, ElementDesc& e, std::vector<std::string>* warnings) {
    if (!j.is_object()) {
        if (warnings) warnings->push_back("an element must be an object");
        return false;
    }
    std::string type = "Panel";
    if (auto it = j.find("type"); it != j.end() && it->is_string()) type = it->get<std::string>();
    if (!parseElementType(type, e.type)) {
        if (warnings) warnings->push_back("unknown element type " + type + " (shown as a Panel)");
        e.type = ElementType::Panel;
    }
    Reader r{warnings, ""};
    r.get(j, "name", e.name);
    r.where = e.name.empty() ? type : e.name;
    r.get(j, "classes", e.classes);
    if (auto it = j.find("layout"); it != j.end()) layoutFromJson(*it, e.layout, r);
    if (auto it = j.find("style"); it != j.end()) ruleFromJson(*it, e.style, r);
    r.get(j, "text", e.text);
    r.get(j, "placeholder", e.placeholder);
    r.get(j, "password", e.password);
    r.get(j, "multiline", e.multiline);
    r.get(j, "maxLength", e.maxLength);
    r.get(j, "value", e.value);
    r.get(j, "min", e.min);
    r.get(j, "max", e.max);
    r.get(j, "step", e.step);
    r.get(j, "checked", e.checked);
    r.get(j, "options", e.options);
    r.get(j, "richText", e.richText);
    r.get(j, "scrollHorizontal", e.scrollHorizontal);
    r.get(j, "scrollVertical", e.scrollVertical);
    if (auto it = j.find("template"); it != j.end()) e.templateDocument = assetFromJson(*it);
    if (auto it = j.find("chart"); it != j.end()) chartFromJson(*it, e.chart, r);
    r.get(j, "visible", e.visible);
    r.get(j, "interactable", e.interactable);
    r.get(j, "ignorePointer", e.ignorePointer);
    if (auto it = j.find("bind"); it != j.end() && it->is_object()) {
        r.get(*it, "text", e.bind.text);
        r.get(*it, "value", e.bind.value);
        r.get(*it, "visible", e.bind.visible);
        r.get(*it, "enabled", e.bind.enabled);
        r.get(*it, "checked", e.bind.checked);
        if (auto c = it->find("classIf"); c != it->end()) e.bind.classIf = argsFromJson(*c);
    }
    if (auto it = j.find("on"); it != j.end() && it->is_object()) {
        if (auto a = it->find("click"); a != it->end()) actionsFromJson(*a, e.onClick, r);
        if (auto a = it->find("change"); a != it->end()) actionsFromJson(*a, e.onChange, r);
        if (auto a = it->find("submit"); a != it->end()) actionsFromJson(*a, e.onSubmit, r);
    }
    if (auto it = j.find("react"); it != j.end() && it->is_array()) {
        for (const auto& x : *it) {
            if (!x.is_object()) continue;
            ReactionDesc rd;
            r.get(x, "event", rd.event);
            if (auto w = x.find("where"); w != x.end()) rd.where = argsFromJson(*w);
            if (auto a = x.find("do"); a != x.end()) actionsFromJson(*a, rd.actions, r);
            if (rd.event.empty()) r.warn("a reaction needs an \"event\"");
            else e.reactions.push_back(std::move(rd));
        }
    }
    if (auto it = j.find("nav"); it != j.end() && it->is_object()) {
        r.get(*it, "up", e.navUp);
        r.get(*it, "down", e.navDown);
        r.get(*it, "left", e.navLeft);
        r.get(*it, "right", e.navRight);
    }
    if (auto it = j.find("children"); it != j.end() && it->is_array()) {
        for (const auto& c : *it) {
            ElementDesc child;
            if (fromJson(c, child, warnings)) e.children.push_back(std::move(child));
        }
    }
    return true;
}

ojson toJson(const DocumentDesc& d) {
    const DocumentDesc def;
    ojson o = ojson::object();
    o["version"] = d.version;
    if (d.scaler != def.scaler) {
        ojson s = ojson::object();
        s["mode"] = d.scaler.mode == ScalerDesc::Mode::ConstantSize ? "constantSize" : "scaleWithScreen";
        if (d.scaler.mode == ScalerDesc::Mode::ScaleWithScreen) {
            s["reference"] = vec2(d.scaler.reference);
            s["match"] = d.scaler.match;
        } else {
            s["scale"] = d.scaler.scale;
        }
        o["scaler"] = std::move(s);
    }
    if (!d.styleSheets.empty()) {
        ojson a = ojson::array();
        for (AssetId id : d.styleSheets) a.push_back(assetToString(id));
        o["styleSheets"] = std::move(a);
    }
    if (!d.tokens.empty()) o["tokens"] = tokensToJson(d.tokens);
    if (!d.classes.empty()) o["classes"] = classesToJson(d.classes);
    if (!d.icons.empty()) o["icons"] = iconsToJson(d.icons);
    if (!d.variables.empty()) o["variables"] = argsToJson(d.variables);
    if (d.navigation) o["navigation"] = true;
    if (!d.firstFocus.empty()) o["firstFocus"] = d.firstFocus;
    if (!d.onCancel.empty()) o["onCancel"] = actionsToJson(d.onCancel);
    o["root"] = toJson(d.root);
    return o;
}

bool fromJson(const ojson& j, DocumentDesc& d, std::vector<std::string>* warnings) {
    if (!j.is_object()) return false;
    d = DocumentDesc{};
    Reader r{warnings, ""};
    r.get(j, "version", d.version);
    if (auto it = j.find("scaler"); it != j.end() && it->is_object()) {
        std::string mode;
        r.get(*it, "mode", mode);
        d.scaler.mode = mode == "constantSize" ? ScalerDesc::Mode::ConstantSize : ScalerDesc::Mode::ScaleWithScreen;
        r.with(*it, "reference", [&](const ojson& v) { return readVec2(v, d.scaler.reference); });
        r.get(*it, "match", d.scaler.match);
        r.get(*it, "scale", d.scaler.scale);
    }
    if (auto it = j.find("styleSheets"); it != j.end() && it->is_array())
        for (const auto& s : *it)
            if (AssetId id = assetFromJson(s)) d.styleSheets.push_back(id);
    if (auto it = j.find("tokens"); it != j.end()) tokensFromJson(*it, d.tokens, r);
    if (auto it = j.find("classes"); it != j.end()) classesFromJson(*it, d.classes, r);
    if (auto it = j.find("icons"); it != j.end()) iconsFromJson(*it, d.icons, r);
    if (auto it = j.find("variables"); it != j.end()) d.variables = argsFromJson(*it);
    r.get(j, "navigation", d.navigation);
    r.get(j, "firstFocus", d.firstFocus);
    if (auto it = j.find("onCancel"); it != j.end()) actionsFromJson(*it, d.onCancel, r);
    if (auto it = j.find("root"); it != j.end()) {
        d.root = ElementDesc{};
        fromJson(*it, d.root, warnings);
    } else {
        d.root = DocumentDesc::make().root;
        r.warn("no \"root\" element");
    }
    return true;
}

ojson toJson(const StyleSheetDesc& s) {
    ojson o = ojson::object();
    o["version"] = s.version;
    o["tokens"] = tokensToJson(s.tokens);
    o["classes"] = classesToJson(s.classes);
    if (!s.icons.empty()) o["icons"] = iconsToJson(s.icons);
    return o;
}

bool fromJson(const ojson& j, StyleSheetDesc& s, std::vector<std::string>* warnings) {
    if (!j.is_object()) return false;
    s = StyleSheetDesc{};
    Reader r{warnings, ""};
    r.get(j, "version", s.version);
    if (auto it = j.find("tokens"); it != j.end()) tokensFromJson(*it, s.tokens, r);
    if (auto it = j.find("classes"); it != j.end()) classesFromJson(*it, s.classes, r);
    if (auto it = j.find("icons"); it != j.end()) iconsFromJson(*it, s.icons, r);
    return true;
}

bool readDocument(const std::filesystem::path& file, DocumentDesc& out, std::string* error, std::vector<std::string>* warnings) {
    ojson j;
    if (!readFile(file, j, error)) return false;
    return fromJson(j, out, warnings);
}

bool writeDocument(const std::filesystem::path& file, const DocumentDesc& doc, std::string* error) {
    return writeFile(file, toJson(doc), error);
}

bool readStyleSheet(const std::filesystem::path& file, StyleSheetDesc& out, std::string* error) {
    ojson j;
    if (!readFile(file, j, error)) return false;
    return fromJson(j, out);
}

bool writeStyleSheet(const std::filesystem::path& file, const StyleSheetDesc& sheet, std::string* error) {
    return writeFile(file, toJson(sheet), error);
}

}  // namespace me::ui

#include "me/ui/UiInstance.h"
#include "me/ui/UiMask.h"
#include "me/ui/UiLocalization.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace me::ui {

namespace {

constexpr int kMaxTemplateDepth = 16;
constexpr float kScrollbarWidth = 8.0f;
constexpr float kWheelStep = 60.0f;  // document units per wheel notch

bool isInteractive(ElementType t) {
    return t == ElementType::Button || t == ElementType::Toggle || t == ElementType::Slider || t == ElementType::InputField ||
           t == ElementType::Dropdown || t == ElementType::Joystick;
}

bool scrolls(ElementType t) { return t == ElementType::ScrollView || t == ElementType::ListView; }

bool hasLabel(ElementType t) {
    return t == ElementType::Text || t == ElementType::Button || t == ElementType::Toggle || t == ElementType::InputField ||
           t == ElementType::Dropdown || t == ElementType::ProgressBar;
}

// Everything but the children (they become nodes of their own).
ElementDesc shallowCopy(const ElementDesc& e) {
    ElementDesc c;
    c.type = e.type;
    c.name = e.name;
    c.classes = e.classes;
    c.layout = e.layout;
    c.style = e.style;
    c.text = e.text;
    c.placeholder = e.placeholder;
    c.chart = e.chart;
    c.password = e.password;
    c.multiline = e.multiline;
    c.maxLength = e.maxLength;
    c.value = e.value;
    c.min = e.min;
    c.max = e.max;
    c.step = e.step;
    c.checked = e.checked;
    c.options = e.options;
    c.richText = e.richText;
    c.scrollHorizontal = e.scrollHorizontal;
    c.scrollVertical = e.scrollVertical;
    c.templateDocument = e.templateDocument;
    c.action = e.action;
    c.actionValue = e.actionValue;
    c.joystick = e.joystick;
    c.visible = e.visible;
    c.interactable = e.interactable;
    c.ignorePointer = e.ignorePointer;
    c.mask = e.mask;
    c.bind = e.bind;
    c.onClick = e.onClick;
    c.onChange = e.onChange;
    c.onSubmit = e.onSubmit;
    c.reactions = e.reactions;
    c.navUp = e.navUp;
    c.navDown = e.navDown;
    c.navLeft = e.navLeft;
    c.navRight = e.navRight;
    c.itemSize = e.itemSize;
    c.columns = e.columns;
    c.showAnimation = e.showAnimation;
    c.hideAnimation = e.hideAnimation;
    return c;
}

Value parseLiteral(const std::string& s) {
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (!s.empty() && end && *end == 0) return Value::num(v);
    if (s == "true") return Value::num(1);
    if (s == "false") return Value::num(0);
    return Value::str(s);
}

int prevCodepoint(const std::string& s, int i) {
    if (i <= 0) return 0;
    --i;
    while (i > 0 && (static_cast<unsigned char>(s[static_cast<size_t>(i)]) & 0xC0) == 0x80) --i;
    return i;
}

int nextCodepoint(const std::string& s, int i) {
    const int n = static_cast<int>(s.size());
    if (i >= n) return n;
    ++i;
    while (i < n && (static_cast<unsigned char>(s[static_cast<size_t>(i)]) & 0xC0) == 0x80) ++i;
    return i;
}

// word movement: spaces, punctuation, word characters (any byte >= 0x80 is a word character)
enum class CharClass { Space, Punct, Word };
CharClass charClass(char ch) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c >= 0x80 || std::isalnum(c) || c == '_') return CharClass::Word;
    if (std::isspace(c)) return CharClass::Space;
    return CharClass::Punct;
}

// Ctrl+Right as in Windows: past the word (or run of punctuation), then past the spaces after it
int nextWord(const std::string& s, int i) {
    const int n = static_cast<int>(s.size());
    if (i >= n) return n;
    const CharClass k = charClass(s[static_cast<size_t>(i)]);
    if (k != CharClass::Space)
        while (i < n && charClass(s[static_cast<size_t>(i)]) == k) ++i;
    while (i < n && charClass(s[static_cast<size_t>(i)]) == CharClass::Space) ++i;
    return i;
}

// Ctrl+Left: back over spaces, then to the start of the word before them
int prevWord(const std::string& s, int i) {
    if (i <= 0) return 0;
    while (i > 0 && charClass(s[static_cast<size_t>(i - 1)]) == CharClass::Space) --i;
    if (i == 0) return 0;
    const CharClass k = charClass(s[static_cast<size_t>(i - 1)]);
    while (i > 0 && charClass(s[static_cast<size_t>(i - 1)]) == k) --i;
    return i;
}

// Measuring when a document has no resources yet: half an em per character.
class EstimateResources final : public UiResources {
public:
    Vec2 measureText(AssetId, float size, std::string_view text, float) override {
        return {size * 0.5f * static_cast<float>(utf8Count(text)), size};
    }
};

}  // namespace

size_t utf8Count(std::string_view s) {
    size_t n = 0;
    for (char c : s)
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++n;
    return n;
}

// ============================================================================ resources

void UiResources::wrapLines(AssetId /*font*/, float /*size*/, std::string_view text, float /*wrapWidth*/, std::vector<std::string_view>& out) {
    out.clear();
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); ++i)
        if (i == text.size() || text[i] == '\n') {
            out.push_back(text.substr(start, i - start));
            start = i + 1;
        }
}

// ============================================================================ loading

UiInstance::UiInstance() = default;
UiInstance::~UiInstance() = default;

void UiInstance::load(std::shared_ptr<const DocumentDesc> doc, UiResources& resources) {
    nodes_.clear();
    byHash_.clear();
    nameCount_.clear();
    classes_.clear();
    tokens_.clear();
    icons_.clear();
    animations_.clear();
    vars_.clear();
    reactions_.clear();
    problems_.clear();
    templates_.clear();
    sheets_.clear();
    hovered_ = pressed_ = focused_ = dropdown_ = dropdownHover_ = scrollDrag_ = -1;
    linkNode_ = link_ = linkDownNode_ = linkDown_ = -1;
    navigating_ = false;
    doc_ = std::move(doc);
    resources_ = &resources;
    ++styleVersion_;
    layoutDirty_ = true;
    touched();
    if (!doc_) return;
    mergeStyles(*doc_, false);
    for (const auto& [name, value] : doc_->variables) setVar(name, parseLiteral(value));
    build(doc_->root, -1, 0);
}

void UiInstance::mergeStyles(const DocumentDesc& doc, bool front) {
    // sheets in order, then the document's own classes; templates' styles go below the host's
    std::vector<std::pair<std::string, const StyleRule*>> rules;
    std::vector<std::pair<std::string, Color>> tokens;
    std::vector<std::pair<std::string, AssetId>> icons;
    // animations: a later one wins, but a template's never replace the host's (non-owning: the descs live as long as
    // the documents and sheets the instance keeps)
    auto addAnimation = [&](const AnimationDesc& a) {
        std::shared_ptr<const AnimationDesc> ptr(std::shared_ptr<const AnimationDesc>{}, &a);
        if (front) animations_.emplace(a.name, std::move(ptr));
        else animations_.insert_or_assign(a.name, std::move(ptr));
    };
    for (AssetId id : doc.styleSheets) {
        auto sheet = resources_ ? resources_->styleSheet(id) : nullptr;
        if (!sheet) {
            problems_.push_back("style sheet " + std::to_string(id) + " not found");
            continue;
        }
        sheets_.push_back(sheet);
        for (const StyleClass& c : sheet->classes) rules.emplace_back(c.name, &c.rule);
        for (const auto& t : sheet->tokens) tokens.push_back(t);
        for (const auto& t : sheet->icons) icons.push_back(t);
        for (const AnimationDesc& a : sheet->animations) addAnimation(a);
    }
    for (const StyleClass& c : doc.classes) rules.emplace_back(c.name, &c.rule);
    for (const auto& t : doc.tokens) tokens.push_back(t);
    for (const auto& t : doc.icons) icons.push_back(t);
    for (const AnimationDesc& a : doc.animations) addAnimation(a);
    if (front) {
        std::unordered_map<std::string, std::vector<const StyleRule*>> added;
        for (const auto& [name, rule] : rules) added[name].push_back(rule);
        for (auto& [name, list] : added) {
            auto& dst = classes_[name];
            dst.insert(dst.begin(), list.begin(), list.end());
        }
        tokens_.insert(tokens_.begin(), tokens.begin(), tokens.end());
        icons_.insert(icons_.begin(), icons.begin(), icons.end());
    } else {
        for (const auto& [name, rule] : rules) classes_[name].push_back(rule);
        tokens_.insert(tokens_.end(), tokens.begin(), tokens.end());
        icons_.insert(icons_.end(), icons.begin(), icons.end());
    }
    ++styleVersion_;
}

int UiInstance::addNode(const ElementDesc& e, int parent) {
    Node n;
    n.desc = shallowCopy(e);
    n.parent = parent;
    n.nameHash = elementHash(e.name);
    n.classes = e.classes;
    n.visible = e.visible;
    n.enabled = e.interactable;
    std::string_view key;
    n.text = e.type != ElementType::InputField && isLocalizationKey(e.text, &key) ? Localization::instance().get(key)
             : e.type != ElementType::InputField && e.text.size() > 1 && e.text[0] == '@' && e.text[1] == '@' ? e.text.substr(1)
                                                                                                               : e.text;
    n.value = e.value;
    n.checked = e.checked;
    n.caret = n.anchor = static_cast<int>(n.text.size());
    if (e.type == ElementType::Dropdown) n.value = std::clamp(std::round(n.value), 0.0f, std::max(0.0f, static_cast<float>(e.options.size()) - 1));
    if (e.type == ElementType::ListView) n.value = -1.0f;  // no item selected
    if (e.type == ElementType::Chart) {
        n.chart = std::make_shared<ChartData>();
        n.chart->configure(e.chart);
    }
    compileBindings(n);
    const int index = static_cast<int>(nodes_.size());
    nodes_.push_back(std::move(n));
    Node& added = nodes_.back();
    if (added.nameHash) {
        byHash_.emplace(added.nameHash, index);
        ++nameCount_[added.nameHash];
    }
    for (size_t r = 0; r < added.desc.reactions.size(); ++r) reactions_.push_back({index, r});
    if (parent >= 0) nodes_[static_cast<size_t>(parent)].children.push_back(index);
    if (e.visible && !e.showAnimation.empty()) play(index, e.showAnimation);
    return index;
}

int UiInstance::build(const ElementDesc& e, int parent, int depth) {
    const int index = addNode(e, parent);
    if (e.type == ElementType::Template && e.templateDocument) {
        auto tdoc = resources_ ? resources_->document(e.templateDocument) : nullptr;
        if (!tdoc) {
            problems_.push_back(e.name + ": template document not found");
        } else if (depth >= kMaxTemplateDepth || tdoc.get() == doc_.get()) {
            problems_.push_back(e.name + ": a template that contains itself");
        } else {
            templates_.push_back(tdoc);
            mergeStyles(*tdoc, true);
            for (const auto& [name, value] : tdoc->variables) {
                Value v;
                if (!var(name, v)) setVar(name, parseLiteral(value));
            }
            build(tdoc->root, index, depth + 1);
        }
    }
    if (e.type == ElementType::ListView) {  // rows come from the first child (or the template document) during layout
        auto data = std::make_shared<Node::ListData>();
        if (e.templateDocument) {
            auto tdoc = resources_ ? resources_->document(e.templateDocument) : nullptr;
            if (!tdoc || tdoc.get() == doc_.get()) {
                problems_.push_back(e.name + ": row template document not found");
            } else {
                templates_.push_back(tdoc);
                mergeStyles(*tdoc, true);
                data->row = std::shared_ptr<const ElementDesc>(tdoc, &tdoc->root);
            }
        } else if (!e.children.empty()) {
            data->row = std::make_shared<const ElementDesc>(e.children.front());
        } else {
            problems_.push_back(e.name + ": a list needs a row (its first child or a template document)");
        }
        nodes_[static_cast<size_t>(index)].list = std::move(data);
        return index;
    }
    for (const ElementDesc& c : e.children) build(c, index, depth + 1);
    return index;
}

void UiInstance::compileBindings(Node& n) {
    const BindingDesc& b = n.desc.bind;
    std::string err;
    const std::string who = n.desc.name.empty() ? elementTypeName(n.desc.type) : n.desc.name;
    auto expr = [&](const std::string& text, Expression& out, const char* what) {
        if (text.empty()) return;
        if (!out.parse(text, &err)) problems_.push_back(who + " (bind." + what + "): " + err);
        else n.hasBindings = true;
    };
    if (!b.text.empty()) {
        if (!n.bindText.parse(b.text, &err)) problems_.push_back(who + " (bind.text): " + err);
        else n.hasBindings = true;
    }
    if (n.desc.type != ElementType::InputField && isLocalizationKey(n.desc.text)) {
        n.keyText.parse(n.desc.text);
        n.hasBindings = true;
    }
    expr(b.value, n.bindValue, "value");
    expr(b.visible, n.bindVisible, "visible");
    expr(b.enabled, n.bindEnabled, "enabled");
    expr(b.checked, n.bindChecked, "checked");
    for (const auto& [cls, text] : b.classIf) {
        Expression e;
        if (!e.parse(text, &err)) {
            problems_.push_back(who + " (bind.classIf " + cls + "): " + err);
            continue;
        }
        n.classIf.emplace_back(cls, std::move(e));
        n.hasBindings = true;
    }
}

// ============================================================================ lookups

int UiInstance::find(std::string_view path) const {
    if (nodes_.empty() || path.empty()) return -1;
    int current = -1;
    while (!path.empty()) {
        const size_t slash = path.find('/');
        const std::string_view part = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view() : path.substr(slash + 1);
        if (part.empty()) continue;
        // breadth first under `current` (the root itself for the first part)
        std::vector<int> queue;
        if (current < 0) queue.push_back(0);
        else queue = nodes_[static_cast<size_t>(current)].children;
        int found = -1;
        for (size_t q = 0; q < queue.size() && found < 0; ++q) {
            const int i = queue[q];
            const Node& n = nodes_[static_cast<size_t>(i)];
            if (!n.alive) continue;
            if (n.desc.name == part) found = i;
            else queue.insert(queue.end(), n.children.begin(), n.children.end());
        }
        if (found < 0) return -1;
        current = found;
    }
    return current;
}

int UiInstance::resolve(uint32_t id) const {
    if (id == 0) return -1;
    if (auto it = byHash_.find(id); it != byHash_.end()) {
        if (isAlive(it->second)) return it->second;
        for (size_t i = 0; i < nodes_.size(); ++i)  // the first one was destroyed: another with that name
            if (nodes_[i].alive && nodes_[i].nameHash == id) return static_cast<int>(i);
    }
    if (id & kHandleBit) {
        const int i = static_cast<int>(id & ~kHandleBit);
        if (isAlive(i)) return i;
    }
    return -1;
}

uint32_t UiInstance::idOf(int index) const {
    if (!isAlive(index)) return 0;
    const Node& n = nodes_[static_cast<size_t>(index)];
    if (n.nameHash) {
        auto it = nameCount_.find(n.nameHash);
        if (it != nameCount_.end() && it->second == 1) return n.nameHash;
    }
    return handleOf(index);
}

bool UiInstance::isShown(int i) const {
    for (; i >= 0; i = nodes_[static_cast<size_t>(i)].parent) {
        const Node& n = nodes_[static_cast<size_t>(i)];
        if (!n.alive || !n.visible) return false;
    }
    return true;
}

bool UiInstance::enabledChain(int i) const {
    for (; i >= 0; i = nodes_[static_cast<size_t>(i)].parent)
        if (!nodes_[static_cast<size_t>(i)].enabled) return false;
    return true;
}

int64_t UiInstance::tagOf(int i) const {
    for (; i >= 0; i = nodes_[static_cast<size_t>(i)].parent)
        if (nodes_[static_cast<size_t>(i)].tag != 0) return nodes_[static_cast<size_t>(i)].tag;
    return 0;
}

int UiInstance::targetOf(int node, const std::string& name) const {
    if (name.empty()) return node;
    return find(name);
}

std::string UiInstance::displayText(int i) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    switch (n.desc.type) {
        case ElementType::InputField:
            if (n.desc.password) return std::string(utf8Count(n.text), '*');
            return n.text;
        case ElementType::Dropdown: {
            const int k = static_cast<int>(std::lround(n.value));
            if (k >= 0 && k < static_cast<int>(n.desc.options.size())) return localize(n.desc.options[static_cast<size_t>(k)]);
            return n.text;
        }
        default: return n.text;
    }
}

float UiInstance::normalizedValue(int i) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    const float range = n.desc.max - n.desc.min;
    if (std::fabs(range) < 1e-9f) return 0.0f;
    return std::clamp((n.value - n.desc.min) / range, 0.0f, 1.0f);
}

void UiInstance::setVar(const std::string& name, Value value) {
    for (auto& [k, v] : vars_)
        if (k == name) {
            v = std::move(value);
            touched();
            return;
        }
    vars_.emplace_back(name, std::move(value));
    touched();
}

bool UiInstance::var(std::string_view name, Value& out) const {
    for (const auto& [k, v] : vars_)
        if (k == name) {
            out = v;
            return true;
        }
    return false;
}

bool UiInstance::Scope::lookup(std::string_view ref, Value& out) {
    if (ref.empty()) return false;
    if (ref[0] == '$') return ui_.var(ref.substr(1), out);
    if (ref[0] == '@' && ref.size() > 1) return lookupLocalized(ref.substr(1), *this, out);  // may hold bindings of its own
    auto prop = [&](int i, std::string_view p) {
        const Node& n = ui_.node(i);
        if (p == "value" || p == "index") out = Value::num(n.value);
        else if (p == "checked") out = Value::num(n.checked ? 1 : 0);
        else if (p == "text") out = Value::str(n.text);
        else if (p == "visible") out = Value::num(ui_.isShown(i) && !ui_.node(i).hiding ? 1 : 0);
        else if (p == "enabled") out = Value::num(n.enabled ? 1 : 0);
        else if (p == "min") out = Value::num(n.desc.min);
        else if (p == "max") out = Value::num(n.desc.max);
        else if (p == "normalized") out = Value::num(ui_.normalizedValue(i));
        else if (p == "hover") out = Value::num((n.state & kStateHover) ? 1 : 0);
        else if (p == "focused") out = Value::num((n.state & kStateFocused) ? 1 : 0);
        else if (p == "tag") out = Value::num(static_cast<double>(ui_.tagOf(i)));
        else if (p == "option") out = Value::str(ui_.displayText(i));
        else return false;
        return true;
    };
    if (ref[0] == '#') {
        std::string_view rest = ref.substr(1);
        const size_t dot = rest.rfind('.');
        const std::string_view name = dot == std::string_view::npos ? rest : rest.substr(0, dot);
        const std::string_view p = dot == std::string_view::npos ? std::string_view("value") : rest.substr(dot + 1);
        const int i = ui_.find(name);
        return i >= 0 && prop(i, p);
    }
    if (ref.size() > 5 && ref.substr(0, 5) == "self." && node_ >= 0) return prop(node_, ref.substr(5));
    if (ref.size() > 5 && ref.substr(0, 5) == "item." && node_ >= 0) {  // the list item a row shows
        int list = -1;
        const int item = ui_.itemOf(node_, &list);
        if (item < 0) return outer_ && outer_->lookup(ref, out);
        const std::string_view field = ref.substr(5);
        if (field == "index") {
            out = Value::num(item);
            return true;
        }
        if (field == "selected") {
            out = Value::num(static_cast<int>(ui_.node(list).value) == item ? 1 : 0);
            return true;
        }
        const Node::ListData& data = *ui_.node(list).list;
        if (static_cast<size_t>(item) < data.items.size())
            for (const auto& [k, v] : data.items[static_cast<size_t>(item)])
                if (k == field) {
                    out = v;
                    return true;
                }
        out = Value::str("");  // not given (yet): empty rather than a binding error
        return true;
    }
    return outer_ && outer_->lookup(ref, out);
}

// ============================================================================ styles

StyleProps UiInstance::cascade(const Node& n, uint32_t state) const {
    StyleProps p = builtinTypeStyle(n.desc.type).resolve(state);
    auto apply = [&](const std::string& name) {
        auto it = classes_.find(name);
        if (it == classes_.end()) return;
        for (const StyleRule* rule : it->second) p.overlay(rule->resolve(state));
    };
    apply(elementTypeName(n.desc.type));  // a class named like the type styles every element of it
    for (const std::string& c : n.classes) apply(c);
    p.overlay(n.desc.style.resolve(state));
    return p;
}

bool UiInstance::token(std::string_view name, Color& out) const {
    for (auto it = tokens_.rbegin(); it != tokens_.rend(); ++it)
        if (it->first == name) {
            out = it->second;
            return true;
        }
    return false;
}

AssetId UiInstance::icon(std::string_view name) const {
    for (auto it = icons_.rbegin(); it != icons_.rend(); ++it)
        if (it->first == name) return it->second;
    return 0;
}

bool UiInstance::isRichText(int i) const {
    if (!isAlive(i)) return false;
    const Node& n = nodes_[static_cast<size_t>(i)];
    const ElementType t = n.desc.type;
    return n.desc.richText && (t == ElementType::Text || t == ElementType::Button || t == ElementType::Toggle);
}

const TextLayout& UiInstance::textLayout(int i, std::string_view text, float wrapWidth, float alignWidth) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.styled || n.styleVersion != styleVersion_) resolveStyle(n, 0.0f);
    if (!n.textCache) n.textCache = std::make_shared<Node::TextCache>();
    Node::TextCache& c = *n.textCache;
    if (c.source == text && c.wrap == wrapWidth && c.align == alignWidth && c.style == styleVersion_ && c.tokens == styleVersion_ && c.layout.lines.size())
        return c.layout;
    const ResolvedStyle& s = n.target;
    TextLayoutParams p;
    p.font = s.font;
    p.boldFont = s.boldFont;
    p.italicFont = s.italicFont;
    p.size = s.fontSize;
    p.wrapWidth = wrapWidth;
    p.alignWidth = alignWidth;
    p.align = s.textAlign;
    p.lineSpacing = s.lineSpacing;
    p.rich = isRichText(i);
    p.token = [this](std::string_view name, Color& out) { return token(name, out); };
    p.icon = [this](std::string_view name) { return icon(name); };
    layoutText(text, p, measurer(), c.layout);
    c.source.assign(text);
    c.wrap = wrapWidth;
    c.align = alignWidth;
    c.style = c.tokens = styleVersion_;
    return c.layout;
}

const TextLayout& UiInstance::labelLayout(int i, Vec2& origin) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.styled || n.styleVersion != styleVersion_) resolveStyle(n, 0.0f);
    const ResolvedStyle& s = n.target;
    const Edges& pad = n.desc.layout.padding;
    Rect r{n.rect.x + pad.left, n.rect.y + pad.top, std::max(0.0f, n.rect.w - pad.horizontal()), std::max(0.0f, n.rect.h - pad.vertical())};
    bool wrap = s.wrap;
    if (n.desc.type == ElementType::Toggle) {  // right of the box
        const float box = s.fontSize * 1.1f + s.fontSize * 0.4f;
        r.x += box;
        r.w = std::max(0.0f, r.w - box);
        wrap = false;
    }
    const TextLayout& l = textLayout(i, n.text, wrap ? r.w : 0.0f, r.w);
    float y = r.y;
    if (s.verticalAlign == VerticalAlign::Middle) y += (r.h - l.size.y) * 0.5f;
    else if (s.verticalAlign == VerticalAlign::Bottom) y += r.h - l.size.y;
    origin = {r.x, y};
    return l;
}

UiResources& UiInstance::measurer() {
    static EstimateResources fallback;
    return resources_ ? *resources_ : static_cast<UiResources&>(fallback);
}

uint32_t UiInstance::shownOffset(int i, int byte) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    byte = std::clamp(byte, 0, static_cast<int>(n.text.size()));
    if (!n.desc.password) return static_cast<uint32_t>(byte);
    return static_cast<uint32_t>(utf8Count(std::string_view(n.text).substr(0, static_cast<size_t>(byte))));  // one '*' per character
}

int UiInstance::textOffset(int i, uint32_t shown) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.desc.password) return std::min(static_cast<int>(shown), static_cast<int>(n.text.size()));
    int byte = 0;
    for (uint32_t k = 0; k < shown && byte < static_cast<int>(n.text.size()); ++k) byte = nextCodepoint(n.text, byte);
    return byte;
}

const TextLayout& UiInstance::fieldLayout(int i, Vec2& origin) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.styled || n.styleVersion != styleVersion_) resolveStyle(n, 0.0f);
    const Edges& pad = n.desc.layout.padding;
    const Rect c{n.rect.x + pad.left, n.rect.y + pad.top, std::max(0.0f, n.rect.w - pad.horizontal()), std::max(0.0f, n.rect.h - pad.vertical())};
    const bool multi = n.desc.multiline && !n.desc.password;
    const TextLayout& l = textLayout(i, displayText(i), multi ? std::max(1.0f, c.w) : 0.0f, multi ? c.w : 0.0f);
    origin = {c.x - n.scroll.x, multi ? c.y - n.scroll.y : c.y + (c.h - l.size.y) * 0.5f};
    return l;
}

void UiInstance::scrollToCaret(int i) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (n.desc.type != ElementType::InputField) return;
    Vec2 origin;
    const TextLayout& l = fieldLayout(i, origin);
    const Edges& pad = n.desc.layout.padding;
    const float w = std::max(0.0f, n.rect.w - pad.horizontal()), h = std::max(0.0f, n.rect.h - pad.vertical());
    const uint32_t shown = shownOffset(i, n.caret);
    const float x = l.caretX(shown, measurer());
    if (x - n.scroll.x > w - 2.0f) n.scroll.x = x - w + 2.0f;
    if (x < n.scroll.x) n.scroll.x = x;
    n.scroll.x = std::clamp(n.scroll.x, 0.0f, std::max(0.0f, l.size.x - w + 2.0f));
    if (n.desc.multiline && !n.desc.password && !l.lines.empty()) {
        const TextLine& line = l.lines[static_cast<size_t>(l.lineOf(shown))];
        if (line.y + line.height - n.scroll.y > h) n.scroll.y = line.y + line.height - h;
        if (line.y < n.scroll.y) n.scroll.y = line.y;
        n.scroll.y = std::clamp(n.scroll.y, 0.0f, std::max(0.0f, l.size.y - h));
    } else {
        n.scroll.y = 0.0f;
    }
    touched();
}

int UiInstance::caretFromPointer(int i, Vec2 p) {
    p = toLocal(i, p);
    Vec2 origin;
    const TextLayout& l = fieldLayout(i, origin);
    return textOffset(i, l.caretAt({p.x - origin.x, p.y - origin.y}, measurer()));
}

int UiInstance::linkUnder(int i, Vec2 p) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.alive || !n.visible || n.hiding) return -1;
    p = unTransform(n, p);
    const bool clips = n.desc.layout.clip || scrolls(n.desc.type);
    if (clips && !n.rect.contains(p)) return -1;
    if (n.desc.mask.shape != MaskShape::None && !maskContains(n.desc.mask, n.rect, n.look.radius, p)) return -1;
    for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        const int found = linkUnder(*it, p);
        if (found >= 0) return found;
    }
    if (!isRichText(i) || !n.rect.contains(p) || n.desc.ignorePointer || !n.textCache || n.textCache->layout.links.empty()) return -1;
    Vec2 origin;
    const TextLayout& l = labelLayout(i, origin);
    const int k = l.linkAt({p.x - origin.x, p.y - origin.y});
    if (k < 0) return -1;
    link_ = k;  // (the caller compares and stores)
    return i;
}

Color UiInstance::resolveColor(const ColorValue& c) const {
    if (c.token.empty()) return c.color;
    for (auto it = tokens_.rbegin(); it != tokens_.rend(); ++it)
        if (it->first == c.token) return it->second;
    if (c.token == "accent") return {0.29f, 0.56f, 0.89f, 1.0f};
    return c.color;
}

void UiInstance::resolveStyle(Node& n, float dt) {
    uint32_t state = n.state;
    if (!n.enabled) state |= kStateDisabled;
    if ((n.desc.type == ElementType::Toggle && n.checked) || (n.desc.type == ElementType::Dropdown && dropdown_ >= 0 && &nodes_[static_cast<size_t>(dropdown_)] == &n))
        state |= kStateSelected;
    if (n.listIndex >= 0 && n.parent >= 0 && static_cast<int>(nodes_[static_cast<size_t>(n.parent)].value) == n.listIndex) state |= kStateSelected;
    if (state != n.styleState || n.styleVersion != styleVersion_) {
        const StyleProps p = cascade(n, state);
        ResolvedStyle t;
        auto col = [&](const std::optional<ColorValue>& v, Color& out) {
            if (v) out = resolveColor(*v);
        };
        col(p.background, t.background);
        col(p.borderColor, t.borderColor);
        col(p.color, t.color);
        col(p.tint, t.tint);
        col(p.fillColor, t.fillColor);
        col(p.handleColor, t.handleColor);
        col(p.shadowColor, t.shadowColor);
        t.borderWidth = p.borderWidth.value_or(0.0f);
        t.radius = p.radius.value_or(0.0f);
        t.fontSize = std::max(1.0f, p.fontSize.value_or(24.0f));
        t.opacity = std::clamp(p.opacity.value_or(1.0f), 0.0f, 1.0f);
        t.shadowSize = p.shadowSize.value_or(0.0f);
        t.shadowOffset = p.shadowOffset.value_or(Vec2{});
        t.translate = p.translate.value_or(Vec2{});
        t.scale = p.scale.value_or(Vec2{1.0f, 1.0f});
        t.transition = p.transition.value_or(0.0f);
        t.font = p.font.value_or(0);
        t.boldFont = p.boldFont.value_or(0);
        t.italicFont = p.italicFont.value_or(0);
        t.lineSpacing = std::clamp(p.lineSpacing.value_or(1.0f), 0.1f, 10.0f);
        t.image = p.image.value_or(0);
        t.imageMode = p.imageMode.value_or(ImageMode::Stretch);
        t.slice = p.slice.value_or(Edges{});
        t.textAlign = p.textAlign.value_or(TextAlign::Left);
        t.verticalAlign = p.verticalAlign.value_or(VerticalAlign::Middle);
        t.wrap = p.wrap.value_or(true);
        // what changes the size of the content needs a new layout
        if (!n.styled || t.fontSize != n.target.fontSize || t.font != n.target.font || t.image != n.target.image || t.wrap != n.target.wrap ||
            t.lineSpacing != n.target.lineSpacing || t.boldFont != n.target.boldFont || t.italicFont != n.target.italicFont)
            layoutDirty_ = true;
        n.target = t;
        n.styleState = state;
        n.styleVersion = styleVersion_;
        touched();
    }
    if (!n.styled || dt <= 0.0f || n.target.transition <= 0.0f) {
        if (!n.styled) n.look = n.target;  // drawn as styled before its first update (rows a list just made)
        if (!n.styled || n.target.transition <= 0.0f) n.shown = n.target;
        n.styled = true;
        return;
    }
    const float k = 1.0f - std::exp(-4.0f * dt / n.target.transition);
    ResolvedStyle s = n.target;
    s.background = lerp(n.shown.background, n.target.background, k);
    s.borderColor = lerp(n.shown.borderColor, n.target.borderColor, k);
    s.color = lerp(n.shown.color, n.target.color, k);
    s.tint = lerp(n.shown.tint, n.target.tint, k);
    s.fillColor = lerp(n.shown.fillColor, n.target.fillColor, k);
    s.handleColor = lerp(n.shown.handleColor, n.target.handleColor, k);
    s.shadowColor = lerp(n.shown.shadowColor, n.target.shadowColor, k);
    s.opacity = n.shown.opacity + (n.target.opacity - n.shown.opacity) * k;
    s.borderWidth = n.shown.borderWidth + (n.target.borderWidth - n.shown.borderWidth) * k;
    s.translate = {n.shown.translate.x + (n.target.translate.x - n.shown.translate.x) * k, n.shown.translate.y + (n.target.translate.y - n.shown.translate.y) * k};
    s.scale = {n.shown.scale.x + (n.target.scale.x - n.shown.scale.x) * k, n.shown.scale.y + (n.target.scale.y - n.shown.scale.y) * k};
    if (s.background != n.shown.background || s.opacity != n.shown.opacity || s.translate != n.shown.translate || s.scale != n.shown.scale) touched();
    n.shown = s;
}

bool UiInstance::hasClass(int i, std::string_view cls) const {
    if (!isAlive(i)) return false;
    const auto& c = nodes_[static_cast<size_t>(i)].classes;
    return std::find(c.begin(), c.end(), cls) != c.end();
}

void UiInstance::addClass(int i, const std::string& cls) {
    if (!isAlive(i) || cls.empty() || hasClass(i, cls)) return;
    nodes_[static_cast<size_t>(i)].classes.push_back(cls);
    ++styleVersion_;
    touched();
}

void UiInstance::removeClass(int i, std::string_view cls) {
    if (!isAlive(i)) return;
    auto& c = nodes_[static_cast<size_t>(i)].classes;
    auto it = std::find(c.begin(), c.end(), cls);
    if (it == c.end()) return;
    c.erase(it);
    ++styleVersion_;
    touched();
}

void UiInstance::flash(int i, const std::string& cls, float seconds) {
    if (!isAlive(i) || cls.empty()) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    for (auto& [c, t] : n.flashes)
        if (c == cls) {
            t = seconds;  // again while flashing: starts over
            return;
        }
    if (hasClass(i, cls)) return;  // already has it for good
    n.flashes.emplace_back(cls, seconds);
    addClass(i, cls);
}

void UiInstance::bind(int i) {
    Scope scope(*this, i, game_);
    const Node& n = nodes_[static_cast<size_t>(i)];
    if (const TextTemplate* source = !n.bindText.empty() ? &n.bindText : !n.keyText.empty() ? &n.keyText : nullptr) {
        std::string t = source->evaluate(scope);
        if (t != nodes_[static_cast<size_t>(i)].text) assignText(i, std::move(t));
    }
    Node& m = nodes_[static_cast<size_t>(i)];
    if (!m.bindValue.empty()) {
        const float v = static_cast<float>(m.bindValue.evaluate(scope).asNumber());
        if (v != m.value && pressed_ != i) {  // a slider being dragged keeps the player's value
            m.value = v;
            touched();
        }
    }
    if (!m.bindVisible.empty()) {
        const bool v = m.bindVisible.evaluate(scope).truthy();
        if (v != wantsVisible(i)) setVisible(i, v);
    }
    if (!m.bindEnabled.empty()) {
        const bool v = m.bindEnabled.evaluate(scope).truthy();
        if (v != m.enabled) setEnabled(i, v);
    }
    if (!m.bindChecked.empty()) {
        const bool v = m.bindChecked.evaluate(scope).truthy();
        if (v != m.checked) {
            m.checked = v;
            touched();
        }
    }
    for (size_t c = 0; c < nodes_[static_cast<size_t>(i)].classIf.size(); ++c) {
        const bool on = nodes_[static_cast<size_t>(i)].classIf[c].second.evaluate(scope).truthy();
        const std::string cls = nodes_[static_cast<size_t>(i)].classIf[c].first;
        if (on) addClass(i, cls);
        else removeClass(i, cls);
    }
}

// ============================================================================ lists

int UiInstance::itemOf(int i, int* list) const {
    for (; i >= 0; i = nodes_[static_cast<size_t>(i)].parent) {
        const Node& n = nodes_[static_cast<size_t>(i)];
        if (n.listIndex >= 0 && n.parent >= 0 && nodes_[static_cast<size_t>(n.parent)].list) {
            if (list) *list = n.parent;
            return n.listIndex;
        }
    }
    return -1;
}

void UiInstance::setListCount(int list, int count) {
    if (!isAlive(list) || !nodes_[static_cast<size_t>(list)].list) return;
    Node::ListData& data = *nodes_[static_cast<size_t>(list)].list;
    data.count = std::max(0, count);
    if (data.items.size() > static_cast<size_t>(data.count)) data.items.resize(static_cast<size_t>(data.count));
    for (int r : data.rows) nodes_[static_cast<size_t>(r)].listIndex = -1;  // rebound by the next layout
    layoutDirty_ = true;
    touched();
}

int UiInstance::listCount(int list) const {
    return isAlive(list) && nodes_[static_cast<size_t>(list)].list ? nodes_[static_cast<size_t>(list)].list->count : 0;
}

void UiInstance::setListItem(int list, int item, const std::string& field, Value value) {
    if (!isAlive(list) || !nodes_[static_cast<size_t>(list)].list || item < 0) return;
    Node::ListData& data = *nodes_[static_cast<size_t>(list)].list;
    if (item >= data.count) setListCount(list, item + 1);
    if (data.items.size() <= static_cast<size_t>(item)) data.items.resize(static_cast<size_t>(item) + 1);
    auto& fields = data.items[static_cast<size_t>(item)];
    for (auto& [k, v] : fields)
        if (k == field) {
            v = std::move(value);
            touched();
            return;
        }
    fields.emplace_back(field, std::move(value));
    touched();
}

void UiInstance::scrollToItem(int list, int item) {
    if (!isAlive(list) || !nodes_[static_cast<size_t>(list)].list) return;
    Node& n = nodes_[static_cast<size_t>(list)];
    const float pitch = n.desc.itemSize + n.desc.layout.gap;
    const float top = static_cast<float>(std::max(0, item) / std::max(1, n.desc.columns)) * pitch;
    const float viewH = std::max(0.0f, n.rect.h - n.desc.layout.padding.vertical());
    if (top < n.scroll.y) n.scroll.y = top;
    else if (top + n.desc.itemSize > n.scroll.y + viewH) n.scroll.y = top + n.desc.itemSize - viewH;
    layoutDirty_ = true;
    touched();
}

void UiInstance::layoutList(int i, const Rect& inner) {
    // only the rows in view exist: each shows the item at its place, and scrolling gives them other items
    const ElementDesc& d = nodes_[static_cast<size_t>(i)].desc;
    const auto data = nodes_[static_cast<size_t>(i)].list;
    const int cols = std::max(1, d.columns);
    const float itemH = std::max(1.0f, d.itemSize), gap = d.layout.gap, pitch = itemH + gap;
    const int count = data->count == 0 && preview_ ? 8 : data->count;  // the editor shows a few rows of an empty list
    const int lines = (count + cols - 1) / cols;
    const float contentH = lines > 0 ? static_cast<float>(lines) * pitch - gap : 0.0f;
    Node& n = nodes_[static_cast<size_t>(i)];
    n.contentSize = {inner.w, contentH + d.layout.padding.bottom};
    n.scroll = {0.0f, std::clamp(n.scroll.y, 0.0f, std::max(0.0f, contentH - inner.h))};
    const int first = static_cast<int>(n.scroll.y / pitch);
    const int inView = (static_cast<int>(std::ceil(inner.h / pitch)) + 1) * cols;
    const int needed = data->row ? std::clamp(count - first * cols, 0, inView) : 0;
    const bool dirty = layoutDirty_;
    while (static_cast<int>(data->rows.size()) < needed) {
        const int row = instantiate(*data->row, i, data->row->name);
        if (row < 0) break;
        nodes_[static_cast<size_t>(row)].listIndex = -1;
        data->rows.push_back(row);
    }
    layoutDirty_ = dirty;
    const float colW = std::max(0.0f, (inner.w - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols));
    const float scrollY = nodes_[static_cast<size_t>(i)].scroll.y;
    for (size_t k = 0; k < data->rows.size(); ++k) {
        const int row = data->rows[k];
        if (!isAlive(row)) continue;
        Node& r = nodes_[static_cast<size_t>(row)];
        if (static_cast<int>(k) >= needed) {
            r.visible = false;  // not in view: kept for later
            continue;
        }
        r.visible = true;
        const int item = first * cols + static_cast<int>(k);
        if (r.listIndex != item) {  // shows another item now: its bindings at once, before it is measured
            r.listIndex = item;
            r.tag = item;
            r.styleState = ~0u;
            std::vector<int> stack{row};
            while (!stack.empty()) {
                const int c = stack.back();
                stack.pop_back();
                if (nodes_[static_cast<size_t>(c)].hasBindings) bind(c);
                if (!nodes_[static_cast<size_t>(c)].styled) resolveStyle(nodes_[static_cast<size_t>(c)], 0.0f);  // a new row: drawn styled at once
                const auto& children = nodes_[static_cast<size_t>(c)].children;
                stack.insert(stack.end(), children.begin(), children.end());
            }
        }
        const int line = item / cols, col = item % cols;
        layoutNode(row, {inner.x + static_cast<float>(col) * (colW + gap), inner.y + static_cast<float>(line) * pitch - scrollY, colW, itemH});
    }
}

// ============================================================================ animations

namespace {

// Where an animation is at `time` seconds: the eased 0..1 (may overshoot) and whether it has ended.
float animationPhase(const AnimationDesc& a, float time, bool& ended) {
    const float duration = std::max(a.duration, 1e-4f);
    const float t = std::max(0.0f, time - a.delay);
    const float total = a.repeat > 0 ? duration * static_cast<float>(a.repeat) : 0.0f;
    ended = a.repeat > 0 && t >= total;
    float phase;
    int cycle;
    if (ended) {
        cycle = a.repeat - 1;
        phase = 1.0f;
    } else {
        cycle = static_cast<int>(t / duration);
        phase = t / duration - static_cast<float>(cycle);
    }
    if (a.alternate && (cycle & 1)) phase = 1.0f - phase;
    return ease(a.easing, phase);
}

// The value of one property at `e` (0..1, may overshoot: then the outer keys extrapolate). False if no key has it.
template <class T, class Get, class Mix>
bool sampleKeys(const std::vector<AnimationKey>& keys, float e, Get get, Mix mix, T& out) {
    const AnimationKey* first = nullptr;
    const AnimationKey* prev = nullptr;
    const AnimationKey* next = nullptr;
    const AnimationKey* last = nullptr;
    const AnimationKey* beforeLast = nullptr;
    const AnimationKey* second = nullptr;
    for (const AnimationKey& k : keys) {
        if (!get(k)) continue;
        if (!first) first = &k;
        else if (!second) second = &k;
        beforeLast = last;
        last = &k;
        if (k.time <= e) prev = &k;
        else if (!next) next = &k;
    }
    if (!first) return false;
    const AnimationKey* a = prev;
    const AnimationKey* b = next;
    if (!a && !b) return false;
    if (!a) {  // before the first key: extrapolate its first segment backwards (undershoot)
        if (!second || e >= 0.0f) {
            out = *get(*first);
            return true;
        }
        a = first;
        b = second;
    } else if (!b) {  // after the last key: extrapolate the last segment (overshoot)
        if (!beforeLast || e <= 1.0f) {
            out = *get(*last);
            return true;
        }
        a = beforeLast;
        b = last;
    }
    const float span = b->time - a->time;
    const float u = span > 1e-6f ? (e - a->time) / span : 1.0f;
    out = mix(*get(*a), *get(*b), u);
    return true;
}

Vec2 mixVec(Vec2 a, Vec2 b, float u) { return {a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u}; }

}  // namespace

std::shared_ptr<const AnimationDesc> UiInstance::animation(std::string_view name) const {
    if (name.empty()) return nullptr;
    auto it = animations_.find(std::string(name));
    if (it != animations_.end()) return it->second;
    if (const AnimationDesc* b = builtinAnimation(name)) return std::shared_ptr<const AnimationDesc>(std::shared_ptr<const AnimationDesc>{}, b);
    return nullptr;
}

bool UiInstance::play(int i, std::string_view name) {
    auto anim = animation(name);
    if (!anim || !isAlive(i)) return false;
    play(i, std::move(anim));
    return true;
}

void UiInstance::play(int i, std::shared_ptr<const AnimationDesc> animation) {
    if (!isAlive(i) || !animation) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    std::erase_if(n.animations, [&](const Node::Animation& a) { return !a.hide && a.desc->name == animation->name; });
    n.animations.push_back({std::move(animation), 0.0f, false, false, false});
    touched();
}

void UiInstance::stop(int i, std::string_view name) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    bool hide = false;
    std::erase_if(n.animations, [&](const Node::Animation& a) {
        const bool match = name.empty() || a.desc->name == name;
        if (match && a.hide) hide = true;
        return match;
    });
    touched();
    if (hide) hideNow(i);
}

void UiInstance::seek(int i, std::shared_ptr<const AnimationDesc> animation, float seconds) {
    if (!isAlive(i) || !animation) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    std::erase_if(n.animations, [&](const Node::Animation& a) { return !a.hide && a.desc->name == animation->name; });
    n.animations.push_back({std::move(animation), std::max(0.0f, seconds), false, false, true});
    touched();
}

bool UiInstance::isPlaying(int i, std::string_view name) const {
    if (!isAlive(i)) return false;
    for (const Node::Animation& a : nodes_[static_cast<size_t>(i)].animations)
        if (!a.done && (name.empty() || a.desc->name == name)) return true;
    return false;
}

Vec2 UiInstance::unTransform(const Node& n, Vec2 p) {
    const ResolvedStyle& s = n.look;
    if (s.translate == Vec2{} && s.scale == Vec2{1.0f, 1.0f}) return p;
    const Vec2 c = n.rect.center();
    const float sx = std::fabs(s.scale.x) > 1e-4f ? s.scale.x : 1e-4f;
    const float sy = std::fabs(s.scale.y) > 1e-4f ? s.scale.y : 1e-4f;
    return {c.x + (p.x - c.x - s.translate.x) / sx, c.y + (p.y - c.y - s.translate.y) / sy};
}

Vec2 UiInstance::toLocal(int i, Vec2 p) const {
    if (!isAlive(i)) return p;
    int chain[64];
    int count = 0;
    for (int k = i; k >= 0 && count < 64; k = nodes_[static_cast<size_t>(k)].parent) chain[count++] = k;
    while (count > 0) p = unTransform(nodes_[static_cast<size_t>(chain[--count])], p);  // the root's first
    return p;
}

void UiInstance::animate(Node& n, float dt) {
    n.look = n.shown;
    if (n.animations.empty()) return;
    bool hideEnded = false;
    for (size_t k = 0; k < n.animations.size();) {
        Node::Animation& run = n.animations[k];
        if (!run.done && !run.paused) run.time += dt;
        const AnimationDesc& a = *run.desc;
        bool ended = false;
        const float e = animationPhase(a, run.time, ended);
        if (run.paused) ended = false;  // seek(): shows the end without ending
        if (ended && !a.hold && !run.hide) {  // the element looks as before
            n.animations.erase(n.animations.begin() + static_cast<ptrdiff_t>(k));
            touched();
            continue;
        }
        if (ended) {
            run.done = true;
            hideEnded |= run.hide;
        }
        float opacity;
        if (sampleKeys(a.keys, e, [](const AnimationKey& key) { return key.opacity ? &*key.opacity : nullptr; },
                       [](float x, float y, float u) { return x + (y - x) * u; }, opacity))
            n.look.opacity *= std::clamp(opacity, 0.0f, 1.0f);
        Vec2 v;
        if (sampleKeys(a.keys, e, [](const AnimationKey& key) { return key.translate ? &*key.translate : nullptr; }, mixVec, v)) {
            n.look.translate.x += v.x;
            n.look.translate.y += v.y;
        }
        if (sampleKeys(a.keys, e, [](const AnimationKey& key) { return key.scale ? &*key.scale : nullptr; }, mixVec, v)) {
            n.look.scale.x *= v.x;
            n.look.scale.y *= v.y;
        }
        auto color = [&](std::optional<ColorValue> AnimationKey::* member, Color& out) {
            std::optional<ColorValue> c;
            auto get = [&](const AnimationKey& key) -> const std::optional<ColorValue>* { return (key.*member) ? &(key.*member) : nullptr; };
            auto mix = [&](const std::optional<ColorValue>& x, const std::optional<ColorValue>& y, float u) {
                Color m = lerp(resolveColor(*x), resolveColor(*y), u);
                m = {std::clamp(m.r, 0.0f, 1.0f), std::clamp(m.g, 0.0f, 1.0f), std::clamp(m.b, 0.0f, 1.0f), std::clamp(m.a, 0.0f, 1.0f)};
                return std::optional<ColorValue>(ColorValue{m, {}});
            };
            if (sampleKeys(a.keys, e, get, mix, c) && c) out = resolveColor(*c);
        };
        color(&AnimationKey::background, n.look.background);
        color(&AnimationKey::color, n.look.color);
        color(&AnimationKey::tint, n.look.tint);
        color(&AnimationKey::borderColor, n.look.borderColor);
        color(&AnimationKey::fillColor, n.look.fillColor);
        ++k;
    }
    touched();
    if (hideEnded) hideNow(static_cast<int>(&n - nodes_.data()));
}

// ============================================================================ frame

void UiInstance::setView(float width, float height) {
    const Vec2 view{width, height};
    if (doc_) {
        const float s = doc_->scaler.factor(width, height);
        const Vec2 size{s > 0 ? width / s : width, s > 0 ? height / s : height};
        if (s != scale_ || size != size_ || fixedSize_) layoutDirty_ = true;
        scale_ = s;
        size_ = size;
    }
    view_ = view;
    fixedSize_ = false;
}

void UiInstance::setFixedSize(Vec2 size, float scale) {
    if (size != size_ || !fixedSize_) layoutDirty_ = true;
    size_ = size;
    scale_ = scale;
    fixedSize_ = true;
}

void UiInstance::update(float dt, ExpressionScope* game) {
    if (nodes_.empty()) return;
    ExpressionScope* saved = game_;
    if (game) game_ = game;
    caretTime_ += dt;
    if (localization_ != Localization::instance().version()) {  // another language: options and placeholders too
        localization_ = Localization::instance().version();
        layoutDirty_ = true;
        touched();
    }
    for (size_t idx = 0; idx < nodes_.size(); ++idx) {
        Node& n = nodes_[idx];
        if (!n.alive) continue;
        // flashes run out
        for (size_t f = 0; f < n.flashes.size();) {
            n.flashes[f].second -= dt;
            if (n.flashes[f].second <= 0.0f) {
                const std::string cls = n.flashes[f].first;
                n.flashes.erase(n.flashes.begin() + static_cast<ptrdiff_t>(f));
                removeClass(static_cast<int>(idx), cls);
            } else {
                ++f;
            }
        }
        if (n.chart) {  // bound series follow their metrics; previews get sample values where code would push
            n.chart->refresh();
            if (preview_) {
                bool empty = false;
                for (const ChartSeriesData& s : n.chart->series) empty |= s.count == 0;
                if (empty) {
                    ChartData sample;
                    sample.fillPreview(n.desc.chart);
                    for (size_t k = 0; k < n.chart->series.size() && k < sample.series.size(); ++k)
                        if (n.chart->series[k].count == 0) n.chart->series[k] = sample.series[k];
                }
            }
        }
        if (n.hasBindings) bind(static_cast<int>(idx));
    }
    // styles of what is shown (hidden subtrees keep theirs until they appear)
    std::vector<int> stack{0};
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        Node& n = nodes_[static_cast<size_t>(i)];
        if (!n.alive || !n.visible) continue;
        resolveStyle(n, dt);
        animate(n, dt);
        if (!n.alive || !n.visible) continue;  // a hide animation ended
        stack.insert(stack.end(), n.children.begin(), n.children.end());
    }
    if (dropdown_ >= 0 && !isShown(dropdown_)) setDropdown(-1);
    game_ = saved;
}

// ============================================================================ layout

void UiInstance::clampSize(const Node& n, float& w, float& h) const {
    const LayoutDesc& l = n.desc.layout;
    if (l.maxSize.x > 0) w = std::min(w, l.maxSize.x);
    if (l.maxSize.y > 0) h = std::min(h, l.maxSize.y);
    w = std::max({w, l.minSize.x, 0.0f});
    h = std::max({h, l.minSize.y, 0.0f});
}

Vec2 UiInstance::measure(int i, float maxWidth) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.styled || n.styleVersion != styleVersion_) resolveStyle(n, 0.0f);
    const LayoutDesc& l = n.desc.layout;
    const ResolvedStyle& s = n.target;
    const float padW = l.padding.horizontal(), padH = l.padding.vertical();
    const float innerMax = maxWidth > 0 ? std::max(0.0f, maxWidth - padW) : 0.0f;
    float cw = 0.0f, ch = 0.0f;
    const ElementType t = n.desc.type;
    if (hasLabel(t)) {
        std::string text = displayText(i);
        if (t == ElementType::InputField && text.empty()) text = localize(n.desc.placeholder);
        float extra = 0.0f;
        if (t == ElementType::Toggle) extra = s.fontSize * 1.1f + s.fontSize * 0.4f;
        if (t == ElementType::Dropdown) extra = s.fontSize * 1.0f;
        const float lineH = resources_ ? resources_->lineHeight(s.font, s.fontSize) : s.fontSize * 1.2f;
        Vec2 ts{0.0f, lineH};
        if (t == ElementType::InputField && n.desc.multiline && !n.desc.password) {
            ts = textLayout(i, text, innerMax > 0 ? std::max(1.0f, innerMax) : 0.0f, 0.0f).size;
        } else if (isRichText(i)) {
            const bool wrap = s.wrap && t != ElementType::Toggle;
            ts = textLayout(i, text, wrap && innerMax > 0 ? std::max(1.0f, innerMax - extra) : 0.0f, 0.0f).size;
        } else if (!text.empty()) {
            const float wrapW = s.wrap && innerMax > 0 ? std::max(1.0f, innerMax - extra) : 0.0f;
            ts = resources_ ? resources_->measureText(s.font, s.fontSize, text, wrapW)
                            : Vec2{s.fontSize * 0.5f * static_cast<float>(utf8Count(text)), lineH};
            ts.y *= s.lineSpacing;
        }
        cw = ts.x + extra;
        ch = std::max(ts.y, lineH);
        if (t == ElementType::Toggle) ch = std::max(ch, s.fontSize * 1.1f);
        if (t == ElementType::InputField) cw = std::max(cw, s.fontSize * 4.0f);
    } else if (t == ElementType::Image) {
        Vec2 px{100.0f, 100.0f};
        if (s.image && resources_) resources_->imageSize(s.image, px);
        cw = px.x;
        ch = px.y;
    } else if (t == ElementType::Slider) {
        cw = 200.0f;
        ch = 24.0f;
    }
    // children
    std::vector<int> items;
    for (int c : n.children)
        if (nodes_[static_cast<size_t>(c)].alive && nodes_[static_cast<size_t>(c)].visible && !nodes_[static_cast<size_t>(c)].desc.layout.ignoreLayout)
            items.push_back(c);
    if (!items.empty()) {
        float w = 0.0f, h = 0.0f;
        const float gap = l.gap;
        switch (l.container) {
            case Container::None:
                for (int c : items) {
                    const Node& cn = nodes_[static_cast<size_t>(c)];
                    const Vec2 b = baseSize(c, {innerMax, 0});
                    w = std::max(w, b.x + cn.desc.layout.margin.horizontal() + std::fabs(cn.desc.layout.position.x));
                    h = std::max(h, b.y + cn.desc.layout.margin.vertical() + std::fabs(cn.desc.layout.position.y));
                }
                break;
            case Container::Row:
                for (size_t k = 0; k < items.size(); ++k) {
                    const Node& cn = nodes_[static_cast<size_t>(items[k])];
                    const Vec2 b = baseSize(items[k], {0, 0});
                    w += b.x + cn.desc.layout.margin.horizontal() + (k ? gap : 0.0f);
                    h = std::max(h, b.y + cn.desc.layout.margin.vertical());
                }
                break;
            case Container::Column:
                for (size_t k = 0; k < items.size(); ++k) {
                    const Node& cn = nodes_[static_cast<size_t>(items[k])];
                    const float avail = innerMax > 0 ? innerMax - cn.desc.layout.margin.horizontal() : 0.0f;
                    const Vec2 b = baseSize(items[k], {avail, 0});
                    w = std::max(w, b.x + cn.desc.layout.margin.horizontal());
                    h += b.y + cn.desc.layout.margin.vertical() + (k ? gap : 0.0f);
                }
                break;
            case Container::Grid: {
                const int cols = std::max(1, l.columns);
                float cellW = l.cellSize.x;
                if (cellW <= 0) {
                    if (innerMax > 0) cellW = std::max(0.0f, (innerMax - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols));
                    else
                        for (int c : items) cellW = std::max(cellW, baseSize(c, {0, 0}).x);
                }
                float cellH = l.cellSize.y;
                if (cellH <= 0)
                    for (int c : items) cellH = std::max(cellH, baseSize(c, {cellW, 0}).y);
                const int rows = (static_cast<int>(items.size()) + cols - 1) / cols;
                const int usedCols = std::min(cols, static_cast<int>(items.size()));
                w = cellW * static_cast<float>(usedCols) + gap * static_cast<float>(usedCols - 1);
                h = cellH * static_cast<float>(rows) + gap * static_cast<float>(rows - 1);
                break;
            }
            case Container::Wrap: {
                float x = 0.0f, lineH = 0.0f;
                for (int c : items) {
                    const Node& cn = nodes_[static_cast<size_t>(c)];
                    const Vec2 b = baseSize(c, {innerMax, 0});
                    const float bw = b.x + cn.desc.layout.margin.horizontal();
                    const float bh = b.y + cn.desc.layout.margin.vertical();
                    if (x > 0 && innerMax > 0 && x + bw > innerMax) {
                        h += lineH + gap;
                        x = 0.0f;
                        lineH = 0.0f;
                    }
                    x += bw + gap;
                    w = std::max(w, x - gap);
                    lineH = std::max(lineH, bh);
                }
                h += lineH;
                break;
            }
        }
        cw = std::max(cw, w);
        ch = std::max(ch, h);
    }
    return {cw + padW, ch + padH};
}

Vec2 UiInstance::baseSize(int i, Vec2 available) {
    const Node& n = nodes_[static_cast<size_t>(i)];
    const LayoutDesc& l = n.desc.layout;
    float w = l.size.x, h = l.size.y;
    if (l.widthMode == SizeMode::Auto) w = measure(i, available.x).x;
    if (l.heightMode == SizeMode::Auto) h = measure(i, w).y;
    if (l.aspect > 0.0f) h = w / l.aspect;
    clampSize(n, w, h);
    return {w, h};
}

Rect UiInstance::anchored(int i, const Rect& parent) {
    const Node& n = nodes_[static_cast<size_t>(i)];
    const LayoutDesc& l = n.desc.layout;
    const bool stretchX = std::fabs(l.anchorMax.x - l.anchorMin.x) > 1e-6f;
    const bool stretchY = std::fabs(l.anchorMax.y - l.anchorMin.y) > 1e-6f;
    const float ax0 = parent.x + l.anchorMin.x * parent.w, ax1 = parent.x + l.anchorMax.x * parent.w;
    const float ay0 = parent.y + l.anchorMin.y * parent.h, ay1 = parent.y + l.anchorMax.y * parent.h;
    float w, h;
    if (stretchX) w = std::max(0.0f, (ax1 - l.margin.right) - (ax0 + l.margin.left));
    else w = l.widthMode == SizeMode::Auto ? measure(i, parent.w).x : l.size.x;
    if (stretchY) h = std::max(0.0f, (ay1 - l.margin.bottom) - (ay0 + l.margin.top));
    else if (l.aspect > 0.0f) h = w / l.aspect;
    else h = l.heightMode == SizeMode::Auto ? measure(i, w).y : l.size.y;
    clampSize(n, w, h);
    Rect r;
    r.w = w;
    r.h = h;
    r.x = stretchX ? ax0 + l.margin.left + l.position.x : ax0 + l.position.x - l.pivot.x * w;
    r.y = stretchY ? ay0 + l.margin.top + l.position.y : ay0 + l.position.y - l.pivot.y * h;
    return r;
}

void UiInstance::layout() {
    if (!layoutDirty_ || nodes_.empty()) return;
    ME_PROFILE_SCOPE("UI: layout");
    static const perf::MetricId layoutTime = perf::metric("UI: layout", perf::Unit::Milliseconds, perf::Kind::Time, "UI");
    perf::Measure measure(layoutTime);
    layoutDirty_ = false;
    const Rect canvas{0.0f, 0.0f, size_.x, size_.y};
    layoutNode(0, anchored(0, canvas));
    if (dropdown_ >= 0) setDropdown(dropdown_);  // the popup follows its dropdown
    touched();
}

void UiInstance::layoutNode(int i, const Rect& r) {
    Node& n = nodes_[static_cast<size_t>(i)];
    n.rect = r;
    const LayoutDesc& l = n.desc.layout;
    const Rect inner{r.x + l.padding.left, r.y + l.padding.top, std::max(0.0f, r.w - l.padding.horizontal()),
                     std::max(0.0f, r.h - l.padding.vertical())};
    if (n.list) {
        layoutList(i, inner);
        return;
    }
    const bool scrolls = n.desc.type == ElementType::ScrollView;
    for (int pass = 0; pass < 2; ++pass) {
        Rect content = inner;
        if (scrolls) {
            content.x -= nodes_[static_cast<size_t>(i)].scroll.x;
            content.y -= nodes_[static_cast<size_t>(i)].scroll.y;
        }
        switch (l.container) {
            case Container::Row: layoutLinear(i, content, true); break;
            case Container::Column: layoutLinear(i, content, false); break;
            case Container::Grid: layoutGrid(i, content); break;
            case Container::Wrap: layoutWrap(i, content); break;
            case Container::None: break;
        }
        for (int c : nodes_[static_cast<size_t>(i)].children) {
            Node& cn = nodes_[static_cast<size_t>(c)];
            if (!cn.alive || !cn.visible) continue;
            if (l.container == Container::None || cn.desc.layout.ignoreLayout) layoutNode(c, anchored(c, content));
        }
        if (!scrolls) return;
        // the content's extent; a scroll that went too far comes back (and lays out again once)
        Node& sv = nodes_[static_cast<size_t>(i)];
        float maxX = 0.0f, maxY = 0.0f;
        for (int c : sv.children) {
            const Node& cn = nodes_[static_cast<size_t>(c)];
            if (!cn.alive || !cn.visible) continue;
            maxX = std::max(maxX, cn.rect.right() + cn.desc.layout.margin.right - content.x);
            maxY = std::max(maxY, cn.rect.bottom() + cn.desc.layout.margin.bottom - content.y);
        }
        sv.contentSize = {maxX + l.padding.right, maxY + l.padding.bottom};
        const Vec2 limit{sv.desc.scrollHorizontal ? std::max(0.0f, maxX - inner.w) : 0.0f,
                         sv.desc.scrollVertical ? std::max(0.0f, maxY - inner.h) : 0.0f};
        const Vec2 clamped{std::clamp(sv.scroll.x, 0.0f, limit.x), std::clamp(sv.scroll.y, 0.0f, limit.y)};
        if (clamped == sv.scroll) return;
        sv.scroll = clamped;
    }
}

void UiInstance::layoutLinear(int i, const Rect& inner, bool row) {
    const LayoutDesc& l = nodes_[static_cast<size_t>(i)].desc.layout;
    std::vector<int> items;
    for (int c : nodes_[static_cast<size_t>(i)].children) {
        const Node& cn = nodes_[static_cast<size_t>(c)];
        if (cn.alive && cn.visible && !cn.desc.layout.ignoreLayout) items.push_back(c);
    }
    if (items.empty()) return;
    const float innerMain = row ? inner.w : inner.h;
    const float innerCross = row ? inner.h : inner.w;
    struct Item {
        float main, cross;
        Align align;
    };
    std::vector<Item> sizes(items.size());
    float total = 0.0f, growSum = 0.0f;
    for (size_t k = 0; k < items.size(); ++k) {
        const int c = items[k];
        const LayoutDesc& cl = nodes_[static_cast<size_t>(c)].desc.layout;
        const Align a = cl.alignSelf == Align::Auto ? l.align : cl.alignSelf;
        const float marginCross = row ? cl.margin.vertical() : cl.margin.horizontal();
        const float crossAvail = std::max(0.0f, innerCross - marginCross);
        float w, h;
        if (row) {
            w = cl.widthMode == SizeMode::Auto ? measure(c, inner.w).x : cl.size.x;
            if (a == Align::Stretch) h = crossAvail;
            else if (cl.aspect > 0.0f) h = w / cl.aspect;
            else h = cl.heightMode == SizeMode::Auto ? measure(c, w).y : cl.size.y;
        } else {
            w = a == Align::Stretch ? crossAvail : (cl.widthMode == SizeMode::Auto ? measure(c, crossAvail).x : cl.size.x);
            if (cl.aspect > 0.0f) h = w / cl.aspect;
            else h = cl.heightMode == SizeMode::Auto ? measure(c, w).y : cl.size.y;
        }
        clampSize(nodes_[static_cast<size_t>(c)], w, h);
        sizes[k] = {row ? w : h, row ? h : w, a};
        total += sizes[k].main + (row ? cl.margin.horizontal() : cl.margin.vertical());
        growSum += std::max(0.0f, cl.grow);
    }
    total += l.gap * static_cast<float>(items.size() - 1);
    float free = innerMain - total;
    if (free > 0.0f && growSum > 0.0f) {
        for (size_t k = 0; k < items.size(); ++k) {
            const int c = items[k];
            Node& cn = nodes_[static_cast<size_t>(c)];
            const float g = std::max(0.0f, cn.desc.layout.grow);
            if (g <= 0.0f) continue;
            float main = sizes[k].main + free * g / growSum;
            float cross = sizes[k].cross;
            // a row child that got wider may need fewer lines
            if (row && sizes[k].align != Align::Stretch && cn.desc.layout.heightMode == SizeMode::Auto && cn.desc.layout.aspect <= 0.0f)
                cross = measure(c, main).y;
            float w = row ? main : cross, h = row ? cross : main;
            clampSize(cn, w, h);
            sizes[k].main = row ? w : h;
            sizes[k].cross = row ? h : w;
        }
        total = l.gap * static_cast<float>(items.size() - 1);
        for (size_t k = 0; k < items.size(); ++k) {
            const LayoutDesc& cl = nodes_[static_cast<size_t>(items[k])].desc.layout;
            total += sizes[k].main + (row ? cl.margin.horizontal() : cl.margin.vertical());
        }
        free = innerMain - total;
    }
    float cursor = row ? inner.x : inner.y;
    float spacing = l.gap;
    if (free > 0.0f) {
        switch (l.justify) {
            case Justify::Center: cursor += free * 0.5f; break;
            case Justify::End: cursor += free; break;
            case Justify::SpaceBetween:
                if (items.size() > 1) spacing += free / static_cast<float>(items.size() - 1);
                else cursor += free * 0.5f;
                break;
            case Justify::SpaceAround: {
                const float each = free / static_cast<float>(items.size());
                cursor += each * 0.5f;
                spacing += each;
                break;
            }
            case Justify::Start: break;
        }
    }
    for (size_t k = 0; k < items.size(); ++k) {
        const int c = items[k];
        const LayoutDesc& cl = nodes_[static_cast<size_t>(c)].desc.layout;
        const float mStart = row ? cl.margin.left : cl.margin.top;
        const float mEnd = row ? cl.margin.right : cl.margin.bottom;
        const float cStart = row ? cl.margin.top : cl.margin.left;
        const float cEnd = row ? cl.margin.bottom : cl.margin.right;
        const float crossOrigin = row ? inner.y : inner.x;
        float crossPos = crossOrigin + cStart;
        switch (sizes[k].align) {
            case Align::Center: crossPos = crossOrigin + cStart + (innerCross - cStart - cEnd - sizes[k].cross) * 0.5f; break;
            case Align::End: crossPos = crossOrigin + innerCross - cEnd - sizes[k].cross; break;
            default: break;
        }
        cursor += mStart;
        Rect r;
        if (row) r = {cursor, crossPos, sizes[k].main, sizes[k].cross};
        else r = {crossPos, cursor, sizes[k].cross, sizes[k].main};
        r.x += cl.position.x;  // a nudge on top of the flow
        r.y += cl.position.y;
        layoutNode(c, r);
        cursor += sizes[k].main + mEnd + spacing;
    }
}

void UiInstance::layoutGrid(int i, const Rect& inner) {
    const LayoutDesc& l = nodes_[static_cast<size_t>(i)].desc.layout;
    std::vector<int> items;
    for (int c : nodes_[static_cast<size_t>(i)].children) {
        const Node& cn = nodes_[static_cast<size_t>(c)];
        if (cn.alive && cn.visible && !cn.desc.layout.ignoreLayout) items.push_back(c);
    }
    if (items.empty()) return;
    const int cols = std::max(1, l.columns);
    const float cellW = l.cellSize.x > 0 ? l.cellSize.x : std::max(0.0f, (inner.w - l.gap * static_cast<float>(cols - 1)) / static_cast<float>(cols));
    float y = inner.y;
    for (size_t start = 0; start < items.size(); start += static_cast<size_t>(cols)) {
        const size_t end = std::min(items.size(), start + static_cast<size_t>(cols));
        float cellH = l.cellSize.y;
        if (cellH <= 0)
            for (size_t k = start; k < end; ++k) {
                const LayoutDesc& cl = nodes_[static_cast<size_t>(items[k])].desc.layout;
                cellH = std::max(cellH, baseSize(items[k], {cellW - cl.margin.horizontal(), 0}).y + cl.margin.vertical());
            }
        for (size_t k = start; k < end; ++k) {
            const int c = items[k];
            const LayoutDesc& cl = nodes_[static_cast<size_t>(c)].desc.layout;
            const float x = inner.x + static_cast<float>(k - start) * (cellW + l.gap);
            float w = cellW - cl.margin.horizontal(), h = cellH - cl.margin.vertical();
            clampSize(nodes_[static_cast<size_t>(c)], w, h);
            layoutNode(c, {x + cl.margin.left + cl.position.x, y + cl.margin.top + cl.position.y, w, h});
        }
        y += cellH + l.gap;
    }
}

void UiInstance::layoutWrap(int i, const Rect& inner) {
    const LayoutDesc& l = nodes_[static_cast<size_t>(i)].desc.layout;
    float x = inner.x, y = inner.y, lineH = 0.0f;
    for (int c : nodes_[static_cast<size_t>(i)].children) {
        const Node& cn = nodes_[static_cast<size_t>(c)];
        if (!cn.alive || !cn.visible || cn.desc.layout.ignoreLayout) continue;
        const LayoutDesc& cl = cn.desc.layout;
        const Vec2 b = baseSize(c, {inner.w - cl.margin.horizontal(), 0});
        const float bw = b.x + cl.margin.horizontal();
        if (x > inner.x && x + bw > inner.x + inner.w + 0.01f) {
            x = inner.x;
            y += lineH + l.gap;
            lineH = 0.0f;
        }
        layoutNode(c, {x + cl.margin.left + cl.position.x, y + cl.margin.top + cl.position.y, b.x, b.y});
        x += bw + l.gap;
        lineH = std::max(lineH, b.y + cl.margin.vertical());
    }
}

bool UiInstance::scrollbar(int i, Rect& track, Rect& thumb) const {
    if (!isAlive(i)) return false;
    const Node& n = nodes_[static_cast<size_t>(i)];
    if (!scrolls(n.desc.type) || !n.desc.scrollVertical) return false;
    const float viewH = n.rect.h;
    const float contentH = n.contentSize.y + n.desc.layout.padding.top;
    if (contentH <= viewH + 0.5f || viewH <= 0.0f) return false;
    track = {n.rect.right() - kScrollbarWidth - 2.0f, n.rect.y + 2.0f, kScrollbarWidth, viewH - 4.0f};
    const float thumbH = std::max(24.0f, track.h * viewH / contentH);
    const float maxScroll = contentH - viewH;
    const float t = maxScroll > 0 ? std::clamp(n.scroll.y / maxScroll, 0.0f, 1.0f) : 0.0f;
    thumb = {track.x, track.y + (track.h - thumbH) * t, track.w, thumbH};
    return true;
}

// ============================================================================ changes

void UiInstance::setText(int i, std::string text) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    if (n.desc.type != ElementType::InputField) {
        if (isLocalizationKey(text)) {
            n.keyText.parse(text);
            n.hasBindings = true;
            Scope scope(*this, i, game_);
            text = n.keyText.evaluate(scope);
        } else {
            n.keyText = TextTemplate{};
            if (text.size() > 1 && text[0] == '@' && text[1] == '@') text.erase(0, 1);
        }
    }
    assignText(i, std::move(text));
}

void UiInstance::assignText(int i, std::string text) {
    Node& n = nodes_[static_cast<size_t>(i)];
    if (n.text == text) return;
    n.text = std::move(text);
    n.caret = std::min(n.caret, static_cast<int>(n.text.size()));
    n.anchor = std::min(n.anchor, static_cast<int>(n.text.size()));
    if (focused_ != i) n.caret = n.anchor = static_cast<int>(n.text.size());
    layoutDirty_ = true;  // auto sizes, wrapping
    touched();
}

void UiInstance::setValue(int i, float value, bool notify) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    if (n.desc.type == ElementType::Dropdown) {
        value = std::clamp(std::round(value), 0.0f, std::max(0.0f, static_cast<float>(n.desc.options.size()) - 1.0f));
        layoutDirty_ = true;
    } else if (n.desc.type == ElementType::Slider || n.desc.type == ElementType::ProgressBar) {
        const float lo = std::min(n.desc.min, n.desc.max), hi = std::max(n.desc.min, n.desc.max);
        value = std::clamp(value, lo, hi);
        if (n.desc.step > 0.0f) value = std::clamp(n.desc.min + std::round((value - n.desc.min) / n.desc.step) * n.desc.step, lo, hi);
    }
    if (n.value == value) return;
    n.value = value;
    touched();
    if (notify) change(i);
}

void UiInstance::setChecked(int i, bool checked, bool notify) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    if (n.checked == checked) return;
    n.checked = checked;
    touched();
    if (notify) change(i);
}

void UiInstance::setVisible(int i, bool visible) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    if (visible) {
        if (n.visible && !n.hiding) return;
        n.hiding = false;
        std::erase_if(n.animations, [](const Node::Animation& a) { return a.hide; });
        n.visible = true;
        layoutDirty_ = true;
        touched();
        if (!n.desc.showAnimation.empty()) play(i, n.desc.showAnimation);
        return;
    }
    if (!n.visible || n.hiding) return;
    std::shared_ptr<const AnimationDesc> anim = n.desc.hideAnimation.empty() ? nullptr : animation(n.desc.hideAnimation);
    if (anim && isShown(i)) {  // stays until the animation ends; input leaves it now
        std::erase_if(n.animations, [&](const Node::Animation& a) { return a.desc->name == n.desc.showAnimation; });
        n.animations.push_back({std::move(anim), 0.0f, true, false, false});
        n.hiding = true;
        touched();
        releaseInside(i);
    } else {
        hideNow(i);
    }
}

void UiInstance::hideNow(int i) {
    Node& n = nodes_[static_cast<size_t>(i)];
    n.hiding = false;
    std::erase_if(n.animations, [](const Node::Animation& a) { return a.hide; });
    n.visible = false;
    layoutDirty_ = true;
    touched();
    releaseInside(i);
}

void UiInstance::releaseInside(int i) {
    {
        auto inside = [&](int k) {
            for (; k >= 0; k = nodes_[static_cast<size_t>(k)].parent)
                if (k == i) return true;
            return false;
        };
        if (focused_ >= 0 && inside(focused_)) focus(-1);
        if (hovered_ >= 0 && inside(hovered_)) {
            nodes_[static_cast<size_t>(hovered_)].state &= ~kStateHover;
            hovered_ = -1;
        }
        if (pressed_ >= 0 && inside(pressed_)) {
            const int p = pressed_;
            pressed_ = -1;
            letGo(p);
        }
        for (size_t k = holds_.size(); k-- > 0;) {
            const int node = holds_[k].node;
            if (!inside(node)) continue;
            holds_.erase(holds_.begin() + static_cast<ptrdiff_t>(k));
            letGo(node);
        }
        if (dropdown_ >= 0 && inside(dropdown_)) setDropdown(-1);
    }
}

void UiInstance::setEnabled(int i, bool enabled) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    if (n.enabled == enabled) return;
    n.enabled = enabled;
    if (!enabled && focused_ == i) focus(-1);
    if (!enabled) {
        const size_t before = holds_.size();
        std::erase_if(holds_, [&](const Hold& h) { return h.node == i; });
        if (holds_.size() != before) letGo(i);
    }
    touched();
}

void UiInstance::setImage(int i, AssetId image) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    n.desc.style.normal.image = image;
    n.styleVersion = 0;  // this node's style again
    layoutDirty_ = true;
    touched();
}

void UiInstance::setPosition(int i, Vec2 position) {
    if (!isAlive(i)) return;
    LayoutDesc& l = nodes_[static_cast<size_t>(i)].desc.layout;
    if (l.position == position) return;
    l.position = position;
    layoutDirty_ = true;
    touched();
}

void UiInstance::setSize(int i, Vec2 size) {
    if (!isAlive(i)) return;
    LayoutDesc& l = nodes_[static_cast<size_t>(i)].desc.layout;
    size.x = std::max(0.0f, size.x);
    size.y = std::max(0.0f, size.y);
    if (l.size == size && l.widthMode == SizeMode::Fixed && l.heightMode == SizeMode::Fixed) return;
    l.size = size;
    l.widthMode = l.heightMode = SizeMode::Fixed;
    layoutDirty_ = true;
    touched();
}

void UiInstance::setOptions(int i, std::vector<std::string> options) {
    if (!isAlive(i)) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    n.desc.options = std::move(options);
    n.value = std::clamp(std::round(n.value), 0.0f, std::max(0.0f, static_cast<float>(n.desc.options.size()) - 1.0f));
    if (dropdown_ == i) setDropdown(i);
    layoutDirty_ = true;
    touched();
}

int UiInstance::instantiate(AssetId templateDocument, int parent, const std::string& name) {
    if (!isAlive(parent) || !resources_) return -1;
    auto tdoc = resources_->document(templateDocument);
    if (!tdoc) return -1;
    templates_.push_back(tdoc);
    mergeStyles(*tdoc, true);
    for (const auto& [k, value] : tdoc->variables) {
        Value v;
        if (!var(k, v)) setVar(k, parseLiteral(value));
    }
    return instantiate(tdoc->root, parent, name);
}

int UiInstance::instantiate(const ElementDesc& element, int parent, const std::string& name) {
    if (!isAlive(parent)) return -1;
    const int index = build(element, parent, 1);
    if (!name.empty()) {
        Node& n = nodes_[static_cast<size_t>(index)];
        if (n.nameHash) --nameCount_[n.nameHash];
        n.desc.name = name;
        n.nameHash = elementHash(name);
        byHash_.emplace(n.nameHash, index);
        ++nameCount_[n.nameHash];
    }
    layoutDirty_ = true;
    touched();
    return index;
}

void UiInstance::destroy(int i) {
    if (!isAlive(i) || i == 0) return;  // the root stays
    std::vector<int> stack{i};
    while (!stack.empty()) {
        const int k = stack.back();
        stack.pop_back();
        Node& n = nodes_[static_cast<size_t>(k)];
        if (!n.alive) continue;
        n.alive = false;
        if (n.nameHash) --nameCount_[n.nameHash];
        if (focused_ == k) focused_ = -1;
        if (hovered_ == k) hovered_ = -1;
        if (pressed_ == k) pressed_ = -1;
        if (tapped_ == k) tapped_ = -1;
        std::erase_if(holds_, [&](const Hold& h) { return h.node == k; });
        if (dropdown_ == k) dropdown_ = -1;
        if (scrollDrag_ == k) scrollDrag_ = -1;
        if (linkNode_ == k) linkNode_ = link_ = -1;
        if (linkDownNode_ == k) linkDownNode_ = linkDown_ = -1;
        stack.insert(stack.end(), n.children.begin(), n.children.end());
    }
    auto& siblings = nodes_[static_cast<size_t>(nodes_[static_cast<size_t>(i)].parent)].children;
    siblings.erase(std::remove(siblings.begin(), siblings.end(), i), siblings.end());
    layoutDirty_ = true;
    touched();
}

void UiInstance::clearChildren(int i) {
    if (!isAlive(i)) return;
    const std::vector<int> children = nodes_[static_cast<size_t>(i)].children;
    for (int c : children) destroy(c);
}

// ============================================================================ actions

void UiInstance::runActions(int node, const std::vector<ActionDesc>& actions, ExpressionScope* extra) {
    // copied: an action may destroy elements (and with them the list it came from)
    const std::vector<ActionDesc> list = actions;
    ExpressionScope* outer = extra ? extra : game_;
    for (const ActionDesc& a : list) {
        const int t = a.kind == ActionKind::SetVar ? node : targetOf(node, a.target);
        switch (a.kind) {
            case ActionKind::Emit:
                if (host_) host_->emit(*this, node, a, outer);
                break;
            case ActionKind::Show: setVisible(t, true); break;
            case ActionKind::Hide: setVisible(t, false); break;
            case ActionKind::Toggle:
                if (isAlive(t)) setVisible(t, !wantsVisible(t));
                break;
            case ActionKind::AddClass: addClass(t, a.value); break;
            case ActionKind::RemoveClass: removeClass(t, a.value); break;
            case ActionKind::ToggleClass:
                if (hasClass(t, a.value)) removeClass(t, a.value);
                else addClass(t, a.value);
                break;
            case ActionKind::Flash: flash(t, a.value, a.seconds); break;
            case ActionKind::SetText: {
                TextTemplate tt;
                std::string err;
                if (!tt.parse(a.value, &err)) break;
                Scope scope(*this, node, outer);
                setText(t, tt.evaluate(scope));
                break;
            }
            case ActionKind::SetVar: {
                Expression e;
                if (a.target.empty() || !e.parse(a.value)) break;
                Scope scope(*this, node, outer);
                setVar(a.target, e.evaluate(scope));
                break;
            }
            case ActionKind::Focus: focus(t); break;
            case ActionKind::Close:
                if (host_) host_->close(*this);
                break;
            case ActionKind::Play:
                if (isAlive(t) && !play(t, a.value)) problems_.push_back("no animation \"" + a.value + "\"");
                break;
            case ActionKind::Stop: stop(t, a.value); break;
            case ActionKind::Count: break;
        }
    }
}

void UiInstance::click(int i) {
    if (!isAlive(i)) return;
    const ElementType t = nodes_[static_cast<size_t>(i)].desc.type;
    if (t == ElementType::Toggle) {
        nodes_[static_cast<size_t>(i)].checked = !nodes_[static_cast<size_t>(i)].checked;
        touched();
        if (!nodes_[static_cast<size_t>(i)].desc.onClick.empty()) runActions(i, nodes_[static_cast<size_t>(i)].desc.onClick);
        change(i);
        return;
    }
    if (t == ElementType::Dropdown) {
        setDropdown(dropdown_ == i ? -1 : i);
        return;
    }
    if (t != ElementType::Button) return;
    runActions(i, nodes_[static_cast<size_t>(i)].desc.onClick);
    if (host_ && isAlive(i)) host_->signal(*this, SignalKind::Click, i);
}

void UiInstance::change(int i) {
    if (!isAlive(i)) return;
    runActions(i, nodes_[static_cast<size_t>(i)].desc.onChange);
    if (host_ && isAlive(i)) host_->signal(*this, SignalKind::Change, i);
}

void UiInstance::submit(int i) {
    if (!isAlive(i)) return;
    runActions(i, nodes_[static_cast<size_t>(i)].desc.onSubmit);
    if (host_ && isAlive(i)) host_->signal(*this, SignalKind::Submit, i);
}

void UiInstance::cancel() {
    const int from = focused_;
    if (doc_) runActions(from >= 0 ? from : 0, doc_->onCancel);
    if (host_) host_->signal(*this, SignalKind::Cancel, from);
}

// ============================================================================ input

int UiInstance::hitNode(int i, Vec2 p) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    if (!n.alive || !n.visible || n.hiding) return -1;
    p = unTransform(n, p);
    const bool inside = n.rect.contains(p);
    const bool clips = n.desc.layout.clip || scrolls(n.desc.type);
    if (clips && !inside) return -1;
    if (n.desc.mask.shape != MaskShape::None && !maskContains(n.desc.mask, n.rect, n.look.radius, p)) return -1;  // outside the shape: nothing of it
    for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        const int h = hitNode(*it, p);
        if (h >= 0) return h;
    }
    if (!inside || n.desc.ignorePointer) return -1;
    const ResolvedStyle& s = n.look;
    const bool solid = isInteractive(n.desc.type) || scrolls(n.desc.type) || s.background.a > 0.01f ||
                       (s.image != 0 && n.desc.type == ElementType::Image) || (s.borderWidth > 0.0f && s.borderColor.a > 0.01f);
    return solid ? i : -1;
}

int UiInstance::hitTest(Vec2 p) const { return nodes_.empty() ? -1 : hitNode(0, p); }

int UiInstance::interactiveAncestor(int i) const {
    for (; i >= 0; i = nodes_[static_cast<size_t>(i)].parent) {
        const Node& n = nodes_[static_cast<size_t>(i)];
        if (isInteractive(n.desc.type)) return enabledChain(i) ? i : -1;
    }
    return -1;
}

int UiInstance::scrollAncestor(int i) const {
    for (; i >= 0; i = nodes_[static_cast<size_t>(i)].parent)
        if (scrolls(nodes_[static_cast<size_t>(i)].desc.type)) return i;
    return -1;
}

bool UiInstance::focusable(int i) const {
    if (!isAlive(i)) return false;
    const Node& n = nodes_[static_cast<size_t>(i)];
    if (!isInteractive(n.desc.type) || n.desc.type == ElementType::Joystick || !isShown(i) || !enabledChain(i)) return false;
    for (int k = i; k >= 0; k = nodes_[static_cast<size_t>(k)].parent)
        if (nodes_[static_cast<size_t>(k)].hiding) return false;
    return true;
}

float UiInstance::dropdownItemHeight() const {
    if (dropdown_ < 0) return 0.0f;
    return nodes_[static_cast<size_t>(dropdown_)].shown.fontSize * 1.7f;
}

void UiInstance::setDropdown(int i) {
    if (dropdown_ >= 0 && dropdown_ != i) {
        nodes_[static_cast<size_t>(dropdown_)].styleState = ~0u;  // selected state off
    }
    dropdown_ = isAlive(i) ? i : -1;
    dropdownHover_ = -1;
    touched();
    if (dropdown_ < 0) return;
    Node& n = nodes_[static_cast<size_t>(dropdown_)];
    n.styleState = ~0u;
    const float itemH = n.shown.fontSize * 1.7f;
    const float h = itemH * static_cast<float>(n.desc.options.size());
    Rect r{n.rect.x, n.rect.bottom() + 4.0f, n.rect.w, h};
    if (r.bottom() > size_.y && n.rect.y - 4.0f - h >= 0.0f) r.y = n.rect.y - 4.0f - h;  // no room below: above
    else if (r.bottom() > size_.y) r.y = std::max(0.0f, size_.y - h);  // nor above: over the dropdown, as much as the document shows
    dropdownRect_ = r;
    dropdownHover_ = static_cast<int>(std::lround(n.value));
}

void UiInstance::focus(int i) {
    if (i == focused_) return;
    if (focused_ >= 0 && isAlive(focused_)) nodes_[static_cast<size_t>(focused_)].state &= ~kStateFocused;
    focused_ = isAlive(i) ? i : -1;
    if (focused_ >= 0) {
        Node& n = nodes_[static_cast<size_t>(focused_)];
        n.state |= kStateFocused;
        n.caret = n.anchor = static_cast<int>(n.text.size());
        caretTime_ = 0.0f;
    }
    if (dropdown_ >= 0 && dropdown_ != focused_) setDropdown(-1);
    touched();
}

void UiInstance::resetPointer() {
    if (hovered_ >= 0 && isAlive(hovered_)) nodes_[static_cast<size_t>(hovered_)].state &= ~kStateHover;
    const int held = pressed_;
    hovered_ = pressed_ = scrollDrag_ = tapped_ = -1;
    letGo(held);
    releaseControls();
    dropdownHover_ = -1;
    // pointer events: the element it was over is left; presses that began here are forgotten (no release follows)
    const int over = pointerNode_;
    pointerNode_ = -1;
    downNode_[0] = downNode_[1] = downNode_[2] = -1;
    hasPointer_ = false;
    if (host_ && over >= 0 && isAlive(over)) host_->pointer(*this, {PointerKind::Exit, over, -1, 0, pointer_});
}

// A button's edges this frame as pointer events: Down on the element under the pointer; Up when the press began
// on this document or the pointer is over it (a drop here of something dragged from elsewhere).
void UiInstance::pointerButton(int button, bool pressed, bool released, int over, const UiInputFrame& in) {
    if (pressed && over >= 0) {
        downNode_[button] = over;
        if (host_) host_->pointer(*this, {PointerKind::Down, over, -1, button, in.pointer});
    }
    if (released) {
        const int began = isAlive(downNode_[button]) ? downNode_[button] : -1;
        const bool here = downNode_[button] >= 0;
        downNode_[button] = -1;
        if (host_ && (here || over >= 0)) host_->pointer(*this, {PointerKind::Up, over, began, button, in.pointer});
    }
}

void UiInstance::sliderFromPointer(int i, Vec2 p) {
    p = toLocal(i, p);
    const Node& n = nodes_[static_cast<size_t>(i)];
    const float handle = n.rect.h * 0.5f;
    const float span = std::max(1.0f, n.rect.w - 2.0f * handle);
    const float t = std::clamp((p.x - n.rect.x - handle) / span, 0.0f, 1.0f);
    setValue(i, n.desc.min + t * (n.desc.max - n.desc.min), true);
}

// ---------------------------------------------------------------- controls that play input actions

bool UiInstance::playsAction(int i) const {
    if (!isAlive(i)) return false;
    const ElementDesc& d = nodes_[static_cast<size_t>(i)].desc;
    return d.type == ElementType::Joystick || (d.type == ElementType::Button && !d.action.empty());
}

int UiInstance::controlAt(Vec2 p) const {
    if (dropdown_ >= 0 && dropdownRect_.contains(p)) return -1;
    const int hit = hitTest(p);
    const int i = hit >= 0 ? interactiveAncestor(hit) : -1;
    return playsAction(i) ? i : -1;
}

bool UiInstance::takesPointer(Vec2 p) {
    if ((dropdown_ >= 0 && dropdownRect_.contains(p)) || hitTest(p) >= 0) return true;
    const int hovered = link_;  // (linkUnder writes it)
    const bool link = !nodes_.empty() && linkUnder(0, p) >= 0;
    link_ = hovered;
    return link;
}

float UiInstance::joystickRadius(int i) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    const float size = n.desc.joystick.size > 0.0f ? n.desc.joystick.size : std::min(n.rect.w, n.rect.h);
    return std::max(1.0f, size * 0.5f);
}

Vec2 UiInstance::joystickCenter(int i) const {
    const Node& n = nodes_[static_cast<size_t>(i)];
    return n.stickHeld && n.desc.joystick.mode != JoystickMode::Fixed ? n.stickCenter : n.rect.center();
}

void UiInstance::stickFromPointer(int i, Vec2 p, bool start) {
    p = toLocal(i, p);
    Node& n = nodes_[static_cast<size_t>(i)];
    if (start) {
        n.stickCenter = p;
        n.stickHeld = true;
    }
    const float radius = joystickRadius(i);
    const Vec2 center = joystickCenter(i);
    Vec2 d{p.x - center.x, p.y - center.y};
    const float length = std::sqrt(d.x * d.x + d.y * d.y);
    if (length > radius) {
        const float in = radius / length;
        if (n.desc.joystick.mode == JoystickMode::Following) n.stickCenter = {center.x + d.x * (1.0f - in), center.y + d.y * (1.0f - in)};
        d = {d.x * in, d.y * in};
    }
    n.stickHandle = d;
    // the dead zone taken out, so the value still starts at 0 past it
    const float push = std::min(length / radius, 1.0f), dead = n.desc.joystick.deadZone;
    const float value = push <= dead ? 0.0f : (push - dead) / (1.0f - dead);
    n.stick = push > 0.0f ? Vec2{d.x / (radius * push) * value, -d.y / (radius * push) * value} : Vec2{};
    touched();
}

void UiInstance::letGo(int i) {
    if (!isAlive(i) || i == pressed_) return;
    for (const Hold& h : holds_)
        if (h.node == i) return;
    Node& n = nodes_[static_cast<size_t>(i)];
    n.state &= ~kStatePressed;
    n.stick = n.stickHandle = {};
    n.stickHeld = false;
    touched();
}

void UiInstance::holdControl(int i, uint32_t finger, Vec2 p) {
    if (!playsAction(i)) return;
    const bool first = !nodes_[static_cast<size_t>(i)].stickHeld;
    holds_.push_back({finger, i, true, false});
    nodes_[static_cast<size_t>(i)].state |= kStatePressed;
    if (nodes_[static_cast<size_t>(i)].desc.type == ElementType::Joystick && first) stickFromPointer(i, p, true);
    touched();
}

void UiInstance::moveControl(uint32_t finger, Vec2 p) {
    for (const Hold& h : holds_) {
        if (h.finger != finger || !isAlive(h.node) || nodes_[static_cast<size_t>(h.node)].desc.type != ElementType::Joystick) continue;
        // a second finger on the same stick does not fight with the first
        const auto one = std::find_if(holds_.begin(), holds_.end(), [&](const Hold& o) { return o.node == h.node; });
        if (one->finger == finger) stickFromPointer(h.node, p, false);
        return;
    }
}

void UiInstance::releaseControl(uint32_t finger, Vec2 p, bool canceled) {
    const auto h = std::find_if(holds_.begin(), holds_.end(), [&](const Hold& o) { return o.finger == finger && !o.lifted; });
    if (h == holds_.end()) return;  // (it was hidden, disabled or destroyed meanwhile)
    const int node = h->node;
    const bool click = !canceled && controlAt(p) == node && nodes_[static_cast<size_t>(node)].desc.type == ElementType::Button;
    if (h->fresh && !canceled) {
        h->lifted = true;  // a tap within one frame: the action still gets it
    } else {
        holds_.erase(h);
        letGo(node);
    }
    if (click) this->click(node);
}

void UiInstance::releaseControls() {
    const std::vector<Hold> holds = std::move(holds_);
    holds_.clear();
    for (const Hold& h : holds) letGo(h.node);
}

void UiInstance::controlValues(std::vector<ControlValue>& out) {
    out.clear();
    auto add = [&](int i) {
        if (!playsAction(i) || !isShown(i) || !enabledChain(i)) return;
        for (const ControlValue& v : out)
            if (v.node == i) return;  // held twice
        const Node& n = nodes_[static_cast<size_t>(i)];
        if (n.desc.action.empty()) return;
        out.push_back({i, n.desc.type == ElementType::Joystick ? n.stick : n.desc.actionValue});
    };
    for (const Hold& h : holds_) add(h.node);
    add(pressed_);
    add(tapped_);
    tapped_ = -1;
    for (size_t k = holds_.size(); k-- > 0;) {
        holds_[k].fresh = false;
        if (!holds_[k].lifted) continue;
        const int node = holds_[k].node;
        holds_.erase(holds_.begin() + static_cast<ptrdiff_t>(k));
        letGo(node);
    }
}

int UiInstance::navigate(int from, int dx, int dy) const {
    if (from >= 0) {  // explicit neighbors first
        const Node& n = nodes_[static_cast<size_t>(from)];
        const std::string& name = dy < 0 ? n.desc.navUp : dy > 0 ? n.desc.navDown : dx < 0 ? n.desc.navLeft : n.desc.navRight;
        if (!name.empty()) {
            const int t = find(name);
            if (focusable(t)) return t;
        }
    }
    const Vec2 c = from >= 0 ? nodes_[static_cast<size_t>(from)].rect.center() : Vec2{0, 0};
    int best = -1;
    float bestScore = 1e30f;
    for (size_t k = 0; k < nodes_.size(); ++k) {
        const int j = static_cast<int>(k);
        if (j == from || !focusable(j)) continue;
        const Rect& r = nodes_[k].rect;
        const Vec2 d{r.center().x - c.x, r.center().y - c.y};
        const float along = dx != 0 ? d.x * static_cast<float>(dx) : d.y * static_cast<float>(dy);
        if (along <= 1.0f) continue;
        const float across = dx != 0 ? std::fabs(d.y) : std::fabs(d.x);
        const float score = along + across * 2.0f;
        if (score < bestScore) {
            bestScore = score;
            best = j;
        }
    }
    return best;
}

void UiInstance::editText(Node& n, const UiInputFrame& in, UiInputResult& r) {
    const int i = static_cast<int>(&n - nodes_.data());
    std::string& t = n.text;
    int& c = n.caret;
    int& a = n.anchor;  // selection: [min(a, c), max(a, c))
    c = std::clamp(c, 0, static_cast<int>(t.size()));
    a = std::clamp(a, 0, static_cast<int>(t.size()));
    const bool word = in.ctrl && !in.alt;  // AltGr (Ctrl+Alt) types characters, it is not a shortcut
    const bool shortcuts = !in.alt;
    const bool password = n.desc.password;
    bool changed = false;

    auto selLo = [&] { return std::min(a, c); };
    auto selHi = [&] { return std::max(a, c); };
    auto deleteSelection = [&] {
        if (a == c) return false;
        const int lo = selLo();
        t.erase(static_cast<size_t>(lo), static_cast<size_t>(selHi() - lo));
        c = a = lo;
        changed = true;
        return true;
    };
    const bool multi = n.desc.multiline && !password;
    auto insertText = [&](std::string_view s) {
        std::string add;
        for (size_t k = 0; k < s.size(); ++k) {
            const char ch = s[k];
            if (ch == '\r' && k + 1 < s.size() && s[k + 1] == '\n') continue;  // CR LF: one space (one line break)
            if (ch == '\n' || ch == '\r') add += multi ? '\n' : ' ';
            else if (ch == '\t') add += ' ';
            else if (static_cast<unsigned char>(ch) >= 0x20 && ch != 0x7F) add += ch;
        }
        if (n.desc.maxLength > 0) {  // whole characters only; the selection makes room
            const size_t kept = utf8Count(t) - utf8Count(std::string_view(t).substr(static_cast<size_t>(selLo()), static_cast<size_t>(selHi() - selLo())));
            const size_t limit = static_cast<size_t>(n.desc.maxLength);
            const size_t room = limit > kept ? limit - kept : 0;
            size_t cut = 0, count = 0;
            while (cut < add.size() && count < room) {
                cut = static_cast<size_t>(nextCodepoint(add, static_cast<int>(cut)));
                ++count;
            }
            add.resize(cut);
        }
        if (add.empty()) return;  // nothing to insert: the selection stays
        deleteSelection();
        t.insert(static_cast<size_t>(c), add);
        c += static_cast<int>(add.size());
        a = c;
        changed = true;
    };
    auto moveCaret = [&](int pos, bool extend) {
        c = std::clamp(pos, 0, static_cast<int>(t.size()));
        if (!extend) a = c;
    };
    // word jumps; a password has no words (its start / end)
    auto wordLeft = [&] { return password ? 0 : prevWord(t, c); };
    auto wordRight = [&] { return password ? static_cast<int>(t.size()) : nextWord(t, c); };

    if (shortcuts && in.selectAll) {
        a = 0;
        c = static_cast<int>(t.size());
    }
    if (shortcuts && (in.copy || in.cut) && a != c && !password) {
        r.copied = t.substr(static_cast<size_t>(selLo()), static_cast<size_t>(selHi() - selLo()));
        if (in.cut) deleteSelection();
    }
    if (shortcuts && in.paste && !in.clipboard.empty()) insertText(in.clipboard);
    if (!in.typed.empty()) insertText(in.typed);
    if (in.backspace && !deleteSelection() && c > 0) {
        const int p = word ? wordLeft() : prevCodepoint(t, c);
        t.erase(static_cast<size_t>(p), static_cast<size_t>(c - p));
        c = a = p;
        changed = true;
    }
    if (in.del && !deleteSelection() && c < static_cast<int>(t.size())) {
        const int nx = word ? wordRight() : nextCodepoint(t, c);
        t.erase(static_cast<size_t>(c), static_cast<size_t>(nx - c));
        a = c;
        changed = true;
    }
    if (in.left) {
        if (word) moveCaret(wordLeft(), in.shift);
        else if (a != c && !in.shift) moveCaret(selLo(), false);  // collapse to the left edge
        else moveCaret(prevCodepoint(t, c), in.shift);
    }
    if (in.right) {
        if (word) moveCaret(wordRight(), in.shift);
        else if (a != c && !in.shift) moveCaret(selHi(), false);
        else moveCaret(nextCodepoint(t, c), in.shift);
    }
    const bool lines = multi && (in.home || in.end || in.lineUp || in.lineDown || in.pageUp || in.pageDown);
    if (lines) {  // by lines: Home / End of the line (Ctrl: of the text), Up / Down keep the x they started at
        Vec2 origin;
        const TextLayout& l = fieldLayout(i, origin);
        UiResources& res = measurer();
        const uint32_t shown = shownOffset(i, c);
        const int line = l.lineOf(shown);
        const bool vertical = in.lineUp || in.lineDown || in.pageUp || in.pageDown;
        if (!vertical) n.caretGoal = -1.0f;
        else if (n.caretGoal < 0.0f) n.caretGoal = l.caretX(shown, res);
        if (in.home) moveCaret(word ? 0 : textOffset(i, l.lines[static_cast<size_t>(line)].begin), in.shift);
        if (in.end) moveCaret(word ? static_cast<int>(t.size()) : textOffset(i, l.caretOnLine(line, 1e30f, res)), in.shift);
        if (vertical) {
            const float viewH = std::max(1.0f, n.rect.h - n.desc.layout.padding.vertical());
            const float lineH = std::max(1.0f, l.lines[static_cast<size_t>(line)].height);
            const int page = std::max(1, static_cast<int>(viewH / lineH) - 1);
            const int step = in.lineUp ? -1 : in.lineDown ? 1 : in.pageUp ? -page : page;
            const int target = line + step;
            if (target < 0) moveCaret(0, in.shift);
            else if (target >= static_cast<int>(l.lines.size())) moveCaret(static_cast<int>(t.size()), in.shift);
            else moveCaret(textOffset(i, l.caretOnLine(target, n.caretGoal, res)), in.shift);
        }
    } else {
        if (in.home) moveCaret(0, in.shift);
        if (in.end) moveCaret(static_cast<int>(t.size()), in.shift);
    }
    if (!lines || !(in.lineUp || in.lineDown || in.pageUp || in.pageDown)) {
        if (in.typed.size() || in.backspace || in.del || in.left || in.right || in.home || in.end || in.paste || in.cut) n.caretGoal = -1.0f;
    }
    const bool newline = multi && in.enter && !word;  // Enter: a new line; Ctrl+Enter submits
    if (newline) insertText("\n");
    const bool shortcut = shortcuts && (in.selectAll || in.copy || in.cut || in.paste);
    const bool acted = in.typed.size() || in.backspace || in.del || in.left || in.right || in.home || in.end || shortcut || lines || newline;
    if (acted) {
        caretTime_ = 0.0f;
        touched();
    }
    if (changed) {
        layoutDirty_ = true;
        change(i);
    }
    if (acted && isAlive(i)) scrollToCaret(i);  // (the wheel may have scrolled it away: that stays until the caret moves)
    if (in.enter && !newline && isAlive(i)) submit(i);
    if (in.escape) focus(-1);
}

UiInputResult UiInstance::processInput(const UiInputFrame& in) {
    UiInputResult r;
    if (nodes_.empty()) return r;
    // --- pointer
    const bool overPopup = dropdown_ >= 0 && in.hasPointer && dropdownRect_.contains(in.pointer);
    const int hit = overPopup ? dropdown_ : (in.hasPointer ? hitTest(in.pointer) : -1);
    r.pointerOver = hit >= 0;
    const int target = hit >= 0 ? interactiveAncestor(hit) : -1;
    if (target != hovered_) {
        if (hovered_ >= 0 && isAlive(hovered_)) nodes_[static_cast<size_t>(hovered_)].state &= ~kStateHover;
        hovered_ = target;
        if (hovered_ >= 0) nodes_[static_cast<size_t>(hovered_)].state |= kStateHover;
        touched();
    }
    if (dropdown_ >= 0) {
        const int h = overPopup ? static_cast<int>((in.pointer.y - dropdownRect_.y) / std::max(1.0f, dropdownItemHeight())) : -1;
        if (overPopup && h != dropdownHover_) {
            dropdownHover_ = h;
            touched();
        }
    }
    // rich text links: hover, and a click (press and release on the same link)
    {
        int link = -1, node = -1;
        if (in.hasPointer && !overPopup && pressed_ < 0) {
            link_ = -1;
            node = linkUnder(0, in.pointer);
            link = node >= 0 ? link_ : -1;
        }
        if (node != linkNode_ || link != link_) touched();
        linkNode_ = node;
        link_ = link;
        if (node >= 0) r.pointerOver = true;
        if (in.pressed && in.hasPointer) {
            linkDownNode_ = node;
            linkDown_ = link;
        }
        if (in.released) {
            if (node >= 0 && node == linkDownNode_ && link == linkDown_ && host_ && nodes_[static_cast<size_t>(node)].textCache) {
                const std::vector<std::string>& links = nodes_[static_cast<size_t>(node)].textCache->layout.links;
                if (link >= 0 && static_cast<size_t>(link) < links.size()) host_->link(*this, node, std::string(links[static_cast<size_t>(link)]));
            }
            linkDownNode_ = linkDown_ = -1;
        }
    }
    // pointer events: what the pointer is over (any element that takes it; an open popup covers them) and the buttons
    {
        pointer_ = in.pointer;
        hasPointer_ = in.hasPointer;
        const int over = overPopup ? -1 : hit;
        if (over != pointerNode_) {
            const int before = pointerNode_;
            pointerNode_ = over;
            if (host_ && before >= 0 && isAlive(before)) host_->pointer(*this, {PointerKind::Exit, before, -1, 0, in.pointer});
            if (host_ && over >= 0) host_->pointer(*this, {PointerKind::Enter, over, -1, 0, in.pointer});
        }
        pointerButton(0, in.pressed && in.hasPointer, in.released, over, in);
        pointerButton(1, (in.otherPressed & 2u) != 0 && in.hasPointer, (in.otherReleased & 2u) != 0, over, in);
        pointerButton(2, (in.otherPressed & 4u) != 0 && in.hasPointer, (in.otherReleased & 4u) != 0, over, in);
    }
    clickClock_ += in.dt;
    const bool wheel = in.hasPointer && (in.wheel.x != 0.0f || in.wheel.y != 0.0f) && hit >= 0 && !overPopup;
    const int wheelField = wheel ? interactiveAncestor(hit) : -1;
    if (wheelField >= 0 && nodes_[static_cast<size_t>(wheelField)].desc.type == ElementType::InputField && nodes_[static_cast<size_t>(wheelField)].desc.multiline) {
        Node& f = nodes_[static_cast<size_t>(wheelField)];  // a multi-line text field scrolls its lines
        Vec2 origin;
        const TextLayout& l = fieldLayout(wheelField, origin);
        const float viewH = std::max(0.0f, f.rect.h - f.desc.layout.padding.vertical());
        f.scroll.y = std::clamp(f.scroll.y - in.wheel.y * kWheelStep, 0.0f, std::max(0.0f, l.size.y - viewH));
        touched();
    } else if (wheel) {
        const int sv = scrollAncestor(hit);
        if (sv >= 0) {
            Node& n = nodes_[static_cast<size_t>(sv)];
            if (n.desc.scrollVertical) n.scroll.y -= in.wheel.y * kWheelStep;
            if (n.desc.scrollHorizontal) n.scroll.x -= (n.desc.scrollVertical ? in.wheel.x : in.wheel.x + in.wheel.y) * kWheelStep;
            n.scroll.x = std::max(0.0f, n.scroll.x);
            n.scroll.y = std::max(0.0f, n.scroll.y);
            layoutDirty_ = true;
            touched();
        }
    }
    if (in.pressed && in.hasPointer && hit >= 0 && !overPopup) {  // a press on a list's row selects its item
        int list = -1;
        const int item = itemOf(hit, &list);
        if (item >= 0) setValue(list, static_cast<float>(item), true);
    }
    if (in.pressed && in.hasPointer) {
        navigating_ = false;
        if (dropdown_ >= 0) {
            const int open = dropdown_;
            if (overPopup) {
                const int option = dropdownHover_;
                setDropdown(-1);
                if (option >= 0 && option < static_cast<int>(nodes_[static_cast<size_t>(open)].desc.options.size()))
                    setValue(open, static_cast<float>(option), true);
                r.pointerCaptured = true;
                return r;  // the click was the popup's
            }
            if (target != open) setDropdown(-1);  // a click elsewhere closes it
        }
        // a scrollbar
        const int sv = hit >= 0 ? scrollAncestor(hit) : -1;
        Rect track, thumb;
        if (sv >= 0 && scrollbar(sv, track, thumb) && in.pointer.x >= track.x - 4.0f) {
            scrollDrag_ = sv;
            scrollGrab_ = thumb.contains(in.pointer) ? in.pointer.y - thumb.y : thumb.h * 0.5f;
        } else if (target >= 0) {
            pressed_ = target;
            nodes_[static_cast<size_t>(target)].state |= kStatePressed;
            const ElementType t = nodes_[static_cast<size_t>(target)].desc.type;
            if (t == ElementType::InputField || t == ElementType::Slider) focus(target);
            else if (focused_ >= 0 && nodes_[static_cast<size_t>(focused_)].desc.type == ElementType::InputField) focus(-1);
            if (t == ElementType::Slider) sliderFromPointer(target, in.pointer);
            if (t == ElementType::Joystick) stickFromPointer(target, in.pointer, true);
            if (playsAction(target)) tapped_ = target;
            if (t == ElementType::InputField) {  // the caret where it was clicked (Shift: the selection grows); a double click selects a word
                Node& f = nodes_[static_cast<size_t>(target)];
                f.caret = caretFromPointer(target, in.pointer);
                if (!in.shift) f.anchor = f.caret;
                const bool twice = lastClickNode_ == target && clickClock_ - lastClick_ < 0.4f &&
                                   std::fabs(in.pointer.x - lastClickAt_.x) < 6.0f && std::fabs(in.pointer.y - lastClickAt_.y) < 6.0f;
                if (twice && !f.desc.password) {
                    f.anchor = f.caret > 0 && charClass(f.text[static_cast<size_t>(f.caret - 1)]) == CharClass::Word ? prevWord(f.text, f.caret) : f.caret;
                    int e = f.caret;
                    while (e < static_cast<int>(f.text.size()) && charClass(f.text[static_cast<size_t>(e)]) == CharClass::Word) ++e;
                    f.caret = e;
                    lastClickNode_ = -1;
                } else {
                    lastClickNode_ = target;
                    lastClick_ = clickClock_;
                    lastClickAt_ = in.pointer;
                }
                f.caretGoal = -1.0f;
                caretTime_ = 0.0f;
                scrollToCaret(target);
            }
            touched();
        } else if (focused_ >= 0) {
            focus(-1);  // a click on nothing takes the focus away (text fields stop typing)
        }
    }
    if (in.down && pressed_ >= 0 && isAlive(pressed_) && nodes_[static_cast<size_t>(pressed_)].desc.type == ElementType::Slider && in.hasPointer)
        sliderFromPointer(pressed_, in.pointer);
    if (in.down && !in.pressed && pressed_ >= 0 && isAlive(pressed_) && nodes_[static_cast<size_t>(pressed_)].desc.type == ElementType::Joystick)
        stickFromPointer(pressed_, in.pointer, false);  // (also past the document's edge)
    if (in.down && !in.pressed && pressed_ >= 0 && isAlive(pressed_) && pressed_ == focused_ && in.hasPointer &&
        nodes_[static_cast<size_t>(pressed_)].desc.type == ElementType::InputField) {  // dragging selects
        Node& f = nodes_[static_cast<size_t>(pressed_)];
        const int c = caretFromPointer(pressed_, in.pointer);
        if (c != f.caret) {
            f.caret = c;
            scrollToCaret(pressed_);
        }
    }
    if (in.down && scrollDrag_ >= 0 && isAlive(scrollDrag_) && in.hasPointer) {
        Rect track, thumb;
        if (scrollbar(scrollDrag_, track, thumb)) {
            Node& n = nodes_[static_cast<size_t>(scrollDrag_)];
            const float contentH = n.contentSize.y + n.desc.layout.padding.top;
            const float maxScroll = std::max(0.0f, contentH - n.rect.h);
            const float t = (in.pointer.y - scrollGrab_ - track.y) / std::max(1.0f, track.h - thumb.h);
            n.scroll.y = std::clamp(t, 0.0f, 1.0f) * maxScroll;
            layoutDirty_ = true;
            touched();
        }
    }
    if (in.released || !in.down) {
        if (pressed_ >= 0 && isAlive(pressed_)) {
            const int p = pressed_;
            pressed_ = -1;
            letGo(p);
            if (in.released && target == p) click(p);
        }
        pressed_ = -1;
        scrollDrag_ = -1;
    }
    r.pointerCaptured = pressed_ >= 0 || scrollDrag_ >= 0;

    // --- keyboard: a focused text field
    if (focused_ >= 0 && isAlive(focused_) && nodes_[static_cast<size_t>(focused_)].desc.type == ElementType::InputField &&
        enabledChain(focused_)) {
        r.keyboardCaptured = true;
        r.wantsText = true;
        const int f = focused_;
        if (in.tab) {
            // Tab: the next control (forms)
            int next = -1;
            const int n = static_cast<int>(nodes_.size());
            for (int k = 1; k < n && next < 0; ++k) {
                const int j = in.shift ? (f - k + n) % n : (f + k) % n;
                if (focusable(j)) next = j;
            }
            if (next >= 0) focus(next);
        } else {
            editText(nodes_[static_cast<size_t>(f)], in, r);
        }
        return r;
    }

    // --- navigation (menus): gamepad, arrow keys, Enter, Escape
    const bool dir = in.navUp || in.navDown || in.navLeft || in.navRight;
    if (dropdown_ >= 0 && (dir || in.submit || in.cancel)) {
        Node& d = nodes_[static_cast<size_t>(dropdown_)];
        const int count = static_cast<int>(d.desc.options.size());
        if (in.navUp) dropdownHover_ = std::max(0, dropdownHover_ - 1);
        if (in.navDown) dropdownHover_ = std::min(count - 1, dropdownHover_ + 1);
        if (in.submit) {
            const int open = dropdown_, option = dropdownHover_;
            setDropdown(-1);
            if (option >= 0 && option < count) setValue(open, static_cast<float>(option), true);
        }
        if (in.cancel) setDropdown(-1);
        r.navigationUsed = true;
        touched();
        return r;
    }
    const bool menus = doc_ && doc_->navigation;
    if (menus && (dir || in.submit)) {
        r.navigationUsed = true;
        navigating_ = true;
        if (focused_ < 0 || !focusable(focused_)) {
            int first = doc_->firstFocus.empty() ? -1 : find(doc_->firstFocus);
            if (!focusable(first)) first = navigate(-1, 0, 1);
            if (!focusable(first))
                for (size_t k = 0; k < nodes_.size() && first < 0; ++k)
                    if (focusable(static_cast<int>(k))) first = static_cast<int>(k);
            focus(first);
        } else if (dir) {
            Node& f = nodes_[static_cast<size_t>(focused_)];
            if (f.desc.type == ElementType::Slider && (in.navLeft || in.navRight)) {
                const float step = f.desc.step > 0.0f ? f.desc.step : (f.desc.max - f.desc.min) * 0.05f;
                setValue(focused_, f.value + (in.navRight ? step : -step), true);
            } else {
                const int next = navigate(focused_, in.navLeft ? -1 : in.navRight ? 1 : 0, in.navUp ? -1 : in.navDown ? 1 : 0);
                if (next >= 0) focus(next);
            }
        } else if (in.submit) {
            const ElementType t = nodes_[static_cast<size_t>(focused_)].desc.type;
            if (t == ElementType::Button || t == ElementType::Toggle || t == ElementType::Dropdown) click(focused_);
        }
    }
    if (in.cancel && (menus || (doc_ && !doc_->onCancel.empty()))) {
        r.navigationUsed = true;
        cancel();
    }
    return r;
}

}  // namespace me::ui

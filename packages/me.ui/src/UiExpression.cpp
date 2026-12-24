#include "me/ui/UiExpression.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "me/ui/UiInstance.h"

namespace me::ui {

namespace {

// Letters in pairs, the capital one first: Latin (Polish, Czech, Turkish, Vietnamese...), Cyrillic.
bool pairedLetters(uint32_t c, uint32_t& capital) {
    const auto pairs = [&](uint32_t first, uint32_t last) { return c >= first && c <= last ? (capital = first + ((c - first) & ~1u), true) : false; };
    return pairs(0x100, 0x12F) || pairs(0x132, 0x137) || pairs(0x139, 0x148) || pairs(0x14A, 0x177) || pairs(0x179, 0x17E) || pairs(0x1CD, 0x1DC) ||
           pairs(0x200, 0x21F) || pairs(0x460, 0x481) || pairs(0x48A, 0x4BF) || pairs(0x4C1, 0x4CE) || pairs(0x4D0, 0x52F) || pairs(0x1E00, 0x1E95) ||
           pairs(0x1EA0, 0x1EFF);
}

struct CaseRange {
    uint32_t first, last, small;  // capitals first..last, their small letters from `small` on
};
constexpr CaseRange kCases[] = {{'A', 'Z', 'a'},          {0xC0, 0xD6, 0xE0},       {0xD8, 0xDE, 0xF8},    {0x178, 0x178, 0xFF},  {0x386, 0x386, 0x3AC},
                                {0x388, 0x38A, 0x3AD},    {0x38C, 0x38C, 0x3CC},    {0x38E, 0x38F, 0x3CD}, {0x391, 0x3A1, 0x3B1}, {0x3A3, 0x3AB, 0x3C3},
                                {0x400, 0x40F, 0x450},    {0x410, 0x42F, 0x430},    {0x4C0, 0x4C0, 0x4CF}};

uint32_t changeCase(uint32_t c, bool upper) {
    for (const CaseRange& r : kCases) {
        if (upper && c >= r.small && c <= r.small + (r.last - r.first)) return c - r.small + r.first;
        if (!upper && c >= r.first && c <= r.last) return c - r.first + r.small;
    }
    if (c == 0x130 || c == 0x131) return upper ? (c == 0x131 ? 'I' : c) : (c == 0x130 ? 'i' : c);  // the Turkish i with and without a dot
    if (upper && c == 0x3C2) return 0x3A3;                                                         // the sigma that ends a word
    if (uint32_t capital = 0; pairedLetters(c, capital)) return upper ? capital : capital + 1;
    return c;
}

// The text in capital or small letters; what is not UTF-8 stays as it is.
std::string changeCase(std::string_view text, bool upper) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const size_t length = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 0;  // (4: no letters with two cases here)
        uint32_t c = length == 1 ? lead : length == 2 ? lead & 0x1Fu : lead & 0x0Fu;
        bool whole = length > 0 && i + length <= text.size();
        for (size_t k = 1; whole && k < length; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            whole = (next & 0xC0) == 0x80;
            c = (c << 6) | (next & 0x3Fu);
        }
        const uint32_t changed = whole ? changeCase(c, upper) : 0;
        if (!whole || changed == c) {
            out.append(text.substr(i, whole ? length : 1));
        } else if (changed < 0x80) {
            out += static_cast<char>(changed);
        } else if (changed < 0x800) {
            out += static_cast<char>(0xC0 | (changed >> 6));
            out += static_cast<char>(0x80 | (changed & 0x3F));
        } else {
            out += static_cast<char>(0xE0 | (changed >> 12));
            out += static_cast<char>(0x80 | ((changed >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (changed & 0x3F));
        }
        i += whole ? length : 1;
    }
    return out;
}

}  // namespace

double Value::asNumber() const {
    if (!isText) return number;
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    return end && end != text.c_str() ? v : 0.0;
}

std::string formatNumber(double v, int decimals) {
    if (!std::isfinite(v)) return "0";
    char buf[64];
    if (decimals >= 0) {
        std::snprintf(buf, sizeof(buf), "%.*f", std::min(decimals, 9), v);
        return buf;
    }
    if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e15) {
        std::snprintf(buf, sizeof(buf), "%.0f", v);
        return std::string(buf) == "-0" ? "0" : buf;
    }
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

std::string Value::asText() const { return isText ? text : formatNumber(number); }

// ============================================================================ expressions

namespace {

enum class Op : uint8_t {
    Number, Text, Ref, Neg, Not, Add, Sub, Mul, Div, Mod, Lt, Le, Gt, Ge, Eq, Ne, And, Or, Cond, Call
};

struct Node {
    Op op = Op::Number;
    double number = 0.0;
    std::string text;  // Text: the string; Ref: the reference; Call: the function
    int a = -1, b = -1, c = -1;
    std::vector<int> args;
};

class Parser {
public:
    Parser(std::string_view s, std::vector<Node>& nodes) : s_(s), nodes_(nodes) {}

    int parseAll(std::string* error) {
        int root = -1;
        try {
            root = ternary();
            skip();
            if (i_ < s_.size()) fail("unexpected '" + std::string(1, s_[i_]) + "'");
        } catch (const std::string& e) {
            if (error) *error = e;
            return -1;
        }
        return root;
    }

private:
    [[noreturn]] void fail(const std::string& what) { throw what + " at " + std::to_string(i_ + 1); }
    void skip() {
        while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }
    bool accept(std::string_view t) {
        skip();
        if (s_.substr(i_, t.size()) == t) {
            i_ += t.size();
            return true;
        }
        return false;
    }
    int add(Node n) {
        nodes_.push_back(std::move(n));
        return static_cast<int>(nodes_.size()) - 1;
    }
    int binary(Op op, int a, int b) {
        Node n;
        n.op = op;
        n.a = a;
        n.b = b;
        return add(std::move(n));
    }

    int ternary() {
        int cond = logicalOr();
        if (accept("?")) {
            int a = ternary();
            if (!accept(":")) fail("expected ':'");
            int b = ternary();
            Node n;
            n.op = Op::Cond;
            n.a = cond;
            n.b = a;
            n.c = b;
            return add(std::move(n));
        }
        return cond;
    }
    int logicalOr() {
        int l = logicalAnd();
        while (accept("||")) l = binary(Op::Or, l, logicalAnd());
        return l;
    }
    int logicalAnd() {
        int l = equality();
        while (accept("&&")) l = binary(Op::And, l, equality());
        return l;
    }
    int equality() {
        int l = comparison();
        for (;;) {
            if (accept("==")) l = binary(Op::Eq, l, comparison());
            else if (accept("!=")) l = binary(Op::Ne, l, comparison());
            else return l;
        }
    }
    int comparison() {
        int l = additive();
        for (;;) {
            if (accept("<=")) l = binary(Op::Le, l, additive());
            else if (accept(">=")) l = binary(Op::Ge, l, additive());
            else if (accept("<")) l = binary(Op::Lt, l, additive());
            else if (accept(">")) l = binary(Op::Gt, l, additive());
            else return l;
        }
    }
    int additive() {
        int l = multiplicative();
        for (;;) {
            if (accept("+")) l = binary(Op::Add, l, multiplicative());
            else if (accept("-")) l = binary(Op::Sub, l, multiplicative());
            else return l;
        }
    }
    int multiplicative() {
        int l = unary();
        for (;;) {
            if (accept("*")) l = binary(Op::Mul, l, unary());
            else if (accept("/")) l = binary(Op::Div, l, unary());
            else if (accept("%")) l = binary(Op::Mod, l, unary());
            else return l;
        }
    }
    int unary() {
        if (accept("-")) {
            Node n;
            n.op = Op::Neg;
            n.a = unary();
            return add(std::move(n));
        }
        if (accept("!")) {
            Node n;
            n.op = Op::Not;
            n.a = unary();
            return add(std::move(n));
        }
        if (accept("+")) return unary();
        return primary();
    }
    int primary() {
        skip();
        if (i_ >= s_.size()) fail("unexpected end");
        const char ch = s_[i_];
        if (ch == '(') {
            ++i_;
            int e = ternary();
            if (!accept(")")) fail("expected ')'");
            return e;
        }
        if (ch == '\'' || ch == '"') {
            const char quote = ch;
            ++i_;
            std::string text;
            while (i_ < s_.size() && s_[i_] != quote) text += s_[i_++];
            if (i_ >= s_.size()) fail("unterminated text");
            ++i_;
            Node n;
            n.op = Op::Text;
            n.text = std::move(text);
            return add(std::move(n));
        }
        if (std::isdigit(static_cast<unsigned char>(ch)) || (ch == '.' && i_ + 1 < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_ + 1])))) {
            const std::string rest(s_.substr(i_));
            char* end = nullptr;
            const double v = std::strtod(rest.c_str(), &end);
            i_ += static_cast<size_t>(end - rest.c_str());
            Node n;
            n.op = Op::Number;
            n.number = v;
            return add(std::move(n));
        }
        auto identStart = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$' || c == '#' || c == '@'; };
        auto identChar = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.'; };
        if (identStart(ch)) {
            const size_t start = i_++;
            // element references may be paths: #Inventory/Slot3.value
            while (i_ < s_.size() && (identChar(s_[i_]) || (ch == '#' && s_[i_] == '/'))) ++i_;
            std::string name(s_.substr(start, i_ - start));
            if (name == "true" || name == "false") {
                Node n;
                n.op = Op::Number;
                n.number = name == "true" ? 1.0 : 0.0;
                return add(std::move(n));
            }
            if (accept("(")) {
                Node n;
                n.op = Op::Call;
                n.text = std::move(name);
                if (!accept(")")) {
                    do {
                        n.args.push_back(ternary());
                    } while (accept(","));
                    if (!accept(")")) fail("expected ')'");
                }
                return add(std::move(n));
            }
            Node n;
            n.op = Op::Ref;
            n.text = std::move(name);
            return add(std::move(n));
        }
        fail("unexpected '" + std::string(1, ch) + "'");
    }

    std::string_view s_;
    size_t i_ = 0;
    std::vector<Node>& nodes_;
};

bool equalValues(const Value& a, const Value& b) {
    if (a.isText || b.isText) return a.asText() == b.asText();
    return a.number == b.number;
}

}  // namespace

struct Expression::Impl {
    std::vector<Node> nodes;
    int root = -1;

    Value eval(int i, ExpressionScope& scope) const {
        if (i < 0) return Value::num(0);
        const Node& n = nodes[static_cast<size_t>(i)];
        auto num = [&](int k) { return eval(k, scope).asNumber(); };
        switch (n.op) {
            case Op::Number: return Value::num(n.number);
            case Op::Text: return Value::str(n.text);
            case Op::Ref: {
                Value v;
                if (!scope.lookup(n.text, v)) return Value::num(0);
                return v;
            }
            case Op::Neg: return Value::num(-num(n.a));
            case Op::Not: return Value::num(eval(n.a, scope).truthy() ? 0 : 1);
            case Op::Add: {
                Value a = eval(n.a, scope), b = eval(n.b, scope);
                if (a.isText || b.isText) return Value::str(a.asText() + b.asText());  // 'HP ' + x
                return Value::num(a.number + b.number);
            }
            case Op::Sub: return Value::num(num(n.a) - num(n.b));
            case Op::Mul: return Value::num(num(n.a) * num(n.b));
            case Op::Div: {
                const double d = num(n.b);
                return Value::num(d == 0.0 ? 0.0 : num(n.a) / d);  // a missing max never gives inf
            }
            case Op::Mod: {
                const double d = num(n.b);
                return Value::num(d == 0.0 ? 0.0 : std::fmod(num(n.a), d));
            }
            case Op::Lt: return Value::num(num(n.a) < num(n.b));
            case Op::Le: return Value::num(num(n.a) <= num(n.b));
            case Op::Gt: return Value::num(num(n.a) > num(n.b));
            case Op::Ge: return Value::num(num(n.a) >= num(n.b));
            case Op::Eq: return Value::num(equalValues(eval(n.a, scope), eval(n.b, scope)));
            case Op::Ne: return Value::num(!equalValues(eval(n.a, scope), eval(n.b, scope)));
            case Op::And: return Value::num(eval(n.a, scope).truthy() && eval(n.b, scope).truthy());
            case Op::Or: return Value::num(eval(n.a, scope).truthy() || eval(n.b, scope).truthy());
            case Op::Cond: return eval(n.a, scope).truthy() ? eval(n.b, scope) : eval(n.c, scope);
            case Op::Call: return call(n, scope);
        }
        return Value::num(0);
    }

    Value call(const Node& n, ExpressionScope& scope) const {
        std::vector<Value> a;
        for (int k : n.args) a.push_back(eval(k, scope));
        auto arg = [&](size_t k) { return k < a.size() ? a[k].asNumber() : 0.0; };
        const std::string& f = n.text;
        if (f == "min" && !a.empty()) {
            double v = arg(0);
            for (size_t k = 1; k < a.size(); ++k) v = std::min(v, arg(k));
            return Value::num(v);
        }
        if (f == "max" && !a.empty()) {
            double v = arg(0);
            for (size_t k = 1; k < a.size(); ++k) v = std::max(v, arg(k));
            return Value::num(v);
        }
        if (f == "clamp") return Value::num(std::clamp(arg(0), std::min(arg(1), arg(2)), std::max(arg(1), arg(2))));
        if (f == "round") {
            const double p = std::pow(10.0, std::clamp(arg(1), 0.0, 9.0));
            return Value::num(std::round(arg(0) * p) / p);
        }
        if (f == "floor") return Value::num(std::floor(arg(0)));
        if (f == "ceil") return Value::num(std::ceil(arg(0)));
        if (f == "abs") return Value::num(std::fabs(arg(0)));
        if (f == "lerp") return Value::num(arg(0) + (arg(1) - arg(0)) * arg(2));
        if (f == "upper" || f == "lower") {
            return Value::str(a.empty() ? std::string() : changeCase(a[0].asText(), f == "upper"));
        }
        if (f == "len") return Value::num(a.empty() ? 0.0 : static_cast<double>(utf8Count(a[0].asText())));  // characters, not bytes
        return Value::num(0);
    }
};

Expression::Expression() : impl_(std::make_unique<Impl>()) {}
Expression::~Expression() = default;
Expression::Expression(const Expression& o) : impl_(std::make_unique<Impl>(*o.impl_)) {}
Expression& Expression::operator=(const Expression& o) {
    if (this != &o) impl_ = std::make_unique<Impl>(*o.impl_);
    return *this;
}
Expression::Expression(Expression&& o) noexcept : impl_(std::move(o.impl_)) {}
Expression& Expression::operator=(Expression&& o) noexcept {
    impl_ = std::move(o.impl_);
    return *this;
}

bool Expression::parse(std::string_view text, std::string* error) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->nodes.clear();
    impl_->root = -1;
    bool blank = std::all_of(text.begin(), text.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)); });
    if (blank) return true;
    Parser p(text, impl_->nodes);
    impl_->root = p.parseAll(error);
    if (impl_->root < 0) impl_->nodes.clear();
    return impl_->root >= 0;
}

bool Expression::empty() const { return !impl_ || impl_->root < 0; }

Value Expression::evaluate(ExpressionScope& scope) const { return empty() ? Value::num(0) : impl_->eval(impl_->root, scope); }

std::vector<std::string> Expression::references() const {
    std::vector<std::string> out;
    if (!impl_) return out;
    for (const Node& n : impl_->nodes)
        if (n.op == Op::Ref && std::find(out.begin(), out.end(), n.text) == out.end()) out.push_back(n.text);
    return out;
}

// ============================================================================ templates

bool TextTemplate::parse(std::string_view text, std::string* error) {
    parts_.clear();
    std::string literal;
    size_t i = 0;
    if (text.size() > 1 && text[0] == '@') {
        if (text[1] != '@') {  // the whole text is a localization key: its string, whatever characters the key has
            Part part;
            part.key = std::string(text.substr(1));
            part.isExpression = true;
            parts_.push_back(std::move(part));
            return true;
        }
        literal += '@';  // "@@...": a literal '@'
        i = 2;
    }
    while (i < text.size()) {
        const char c = text[i];
        if (c == '{' && i + 1 < text.size() && text[i + 1] == '{') {
            literal += '{';
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < text.size() && text[i + 1] == '}') {
            literal += '}';
            i += 2;
            continue;
        }
        if (c != '{') {
            literal += c;
            ++i;
            continue;
        }
        // an expression up to the matching '}' (quotes may contain braces)
        size_t j = i + 1;
        char quote = 0;
        int depth = 0;
        for (; j < text.size(); ++j) {
            const char d = text[j];
            if (quote) {
                if (d == quote) quote = 0;
            } else if (d == '\'' || d == '"') {
                quote = d;
            } else if (d == '(') {
                ++depth;
            } else if (d == ')') {
                --depth;
            } else if (d == '}' && depth <= 0) {
                break;
            }
        }
        if (j >= text.size()) {
            if (error) *error = "'{' without '}'";
            parts_.clear();
            return false;
        }
        std::string_view inner = text.substr(i + 1, j - i - 1);
        Part part;
        // a format after the last ':' outside quotes and outside a ?: (a ':' that follows a '?' is the ternary's)
        size_t colon = std::string_view::npos;
        int questions = 0;
        quote = 0;
        for (size_t k = 0; k < inner.size(); ++k) {
            const char d = inner[k];
            if (quote) {
                if (d == quote) quote = 0;
                continue;
            }
            if (d == '\'' || d == '"') quote = d;
            else if (d == '?') ++questions;
            else if (d == ':') {
                if (questions > 0) --questions;
                else colon = k;
            }
        }
        std::string_view expr = inner;
        if (colon != std::string_view::npos) {
            std::string_view fmt = inner.substr(colon + 1);
            while (!fmt.empty() && fmt.front() == ' ') fmt.remove_prefix(1);
            while (!fmt.empty() && fmt.back() == ' ') fmt.remove_suffix(1);
            expr = inner.substr(0, colon);
            if (fmt == "%") {
                part.percent = true;
                part.decimals = 0;
            } else if (fmt == "t") {
                part.time = true;
            } else if (!fmt.empty() && std::all_of(fmt.begin(), fmt.end(), [](char d) { return std::isdigit(static_cast<unsigned char>(d)); })) {
                part.decimals = std::atoi(std::string(fmt).c_str());
            } else if (fmt.size() > 1 && fmt.back() == '%' &&
                       std::all_of(fmt.begin(), fmt.end() - 1, [](char d) { return std::isdigit(static_cast<unsigned char>(d)); })) {
                part.percent = true;
                part.decimals = std::atoi(std::string(fmt.substr(0, fmt.size() - 1)).c_str());
            } else {
                expr = inner;  // not a format: part of the expression (it will fail to parse if wrong)
            }
        }
        if (!literal.empty()) {
            Part lit;
            lit.literal = std::move(literal);
            parts_.push_back(std::move(lit));
            literal.clear();
        }
        std::string err;
        if (!part.expression.parse(expr, &err)) {
            if (error) *error = "{" + std::string(inner) + "}: " + err;
            parts_.clear();
            return false;
        }
        part.isExpression = true;
        {
            const std::vector<std::string> refs = part.expression.references();
            part.trusted = !refs.empty() && std::all_of(refs.begin(), refs.end(), [](const std::string& r) { return !r.empty() && r[0] == '@'; });
        }
        parts_.push_back(std::move(part));
        i = j + 1;
    }
    if (!literal.empty()) {
        Part lit;
        lit.literal = std::move(literal);
        parts_.push_back(std::move(lit));
    }
    return true;
}

bool TextTemplate::constant() const {
    return std::none_of(parts_.begin(), parts_.end(), [](const Part& p) { return p.isExpression; });
}

std::string TextTemplate::evaluate(ExpressionScope& scope) const {
    std::string out;
    const bool escape = scope.escapesMarkup();
    for (const Part& p : parts_) {
        const size_t start = out.size();
        if (!p.isExpression) {
            out += p.literal;
            continue;
        }
        if (!p.key.empty()) {
            Value v;
            if (scope.lookup("@" + p.key, v)) out += v.asText();
            else out += p.key;
            continue;
        }
        const Value v = p.expression.evaluate(scope);
        if (p.time) {
            const double total = std::max(0.0, v.asNumber());
            const long long s = static_cast<long long>(total);
            char buf[32];
            if (s >= 3600) std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", s / 3600, (s / 60) % 60, s % 60);
            else std::snprintf(buf, sizeof(buf), "%lld:%02lld", s / 60, s % 60);
            out += buf;
        } else if (p.percent) {
            out += formatNumber(v.asNumber() * 100.0, std::max(p.decimals, 0)) + "%";
        } else if (p.decimals >= 0 && !v.isText) {
            out += formatNumber(v.number, p.decimals);
        } else {
            out += v.asText();
        }
        if (escape && !p.trusted && out.find('<', start) != std::string::npos) {
            std::string inserted = out.substr(start);
            out.resize(start);
            for (char c : inserted) {
                out += c;
                if (c == '<') out += '<';
            }
        }
    }
    return out;
}

}  // namespace me::ui

#include "Formula.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace me::audio {

namespace {

constexpr int kStack = 64;
constexpr float kTau = 6.28318530718f;

struct NameInfo {
    const char* name;
    Formula::Name index;
    const char* help;
};
constexpr NameInfo kNameInfos[] = {
    {"t", Formula::T, "seconds since the start"},
    {"a", Formula::A, "the input A (b, c, d: the others)"},
    {"b", Formula::B, ""},
    {"c", Formula::C, ""},
    {"d", Formula::D, ""},
    {"f", Formula::F, "the key's frequency in Hz"},
    {"v", Formula::V, "how hard the key was struck, 0 to 1"},
    {"gate", Formula::Gate, "1 while the key is held, then 0"},
    {"sr", Formula::Rate, "samples per second"},
    {"y", Formula::Y, "what the formula gave one sample ago (y2: two samples ago): filters and feedback"},
    {"y2", Formula::Y2, ""},
};

struct FunctionInfo {
    const char* name;
    int arguments;
    const char* help;
    float (*call)(const float* x, SoundRandom& random);
};
float fractOf(float x) { return x - std::floor(x); }
const FunctionInfo kFunctions[] = {
    {"sin", 1, "sin(x), cos(x), tan(x): x in radians", [](const float* x, SoundRandom&) { return std::sin(x[0]); }},
    {"cos", 1, "", [](const float* x, SoundRandom&) { return std::cos(x[0]); }},
    {"tan", 1, "", [](const float* x, SoundRandom&) { return std::tan(x[0]); }},
    {"tanh", 1, "tanh(x), atan(x): soft clipping", [](const float* x, SoundRandom&) { return std::tanh(x[0]); }},
    {"atan", 1, "", [](const float* x, SoundRandom&) { return std::atan(x[0]); }},
    {"osc", 1, "osc(p), saw(p), tri(p), sqr(p): waves, p counts cycles: osc(f * t)", [](const float* x, SoundRandom&) { return std::sin(kTau * fractOf(x[0])); }},
    {"saw", 1, "", [](const float* x, SoundRandom&) { return 2.0f * fractOf(x[0]) - 1.0f; }},
    {"tri", 1, "", [](const float* x, SoundRandom&) { return 1.0f - 4.0f * std::fabs(fractOf(x[0] + 0.25f) - 0.5f); }},
    {"sqr", 1, "", [](const float* x, SoundRandom&) { return fractOf(x[0]) < 0.5f ? 1.0f : -1.0f; }},
    {"noise", 0, "noise(): a new random value from -1 to 1 for every sample", [](const float*, SoundRandom& r) { return r.bipolar(); }},
    {"exp", 1, "exp(x), log(x), sqrt(x), abs(x), sign(x)", [](const float* x, SoundRandom&) { return std::exp(std::min(x[0], 80.0f)); }},
    {"log", 1, "", [](const float* x, SoundRandom&) { return std::log(std::max(x[0], 1e-20f)); }},
    {"sqrt", 1, "", [](const float* x, SoundRandom&) { return std::sqrt(std::max(x[0], 0.0f)); }},
    {"abs", 1, "", [](const float* x, SoundRandom&) { return std::fabs(x[0]); }},
    {"sign", 1, "", [](const float* x, SoundRandom&) { return x[0] > 0.0f ? 1.0f : x[0] < 0.0f ? -1.0f : 0.0f; }},
    {"floor", 1, "floor(x), ceil(x), round(x), fract(x)", [](const float* x, SoundRandom&) { return std::floor(x[0]); }},
    {"ceil", 1, "", [](const float* x, SoundRandom&) { return std::ceil(x[0]); }},
    {"round", 1, "", [](const float* x, SoundRandom&) { return std::round(x[0]); }},
    {"fract", 1, "", [](const float* x, SoundRandom&) { return fractOf(x[0]); }},
    {"min", 2, "min(a, b), max(a, b), clamp(x, low, high)", [](const float* x, SoundRandom&) { return std::min(x[0], x[1]); }},
    {"max", 2, "", [](const float* x, SoundRandom&) { return std::max(x[0], x[1]); }},
    {"clamp", 3, "", [](const float* x, SoundRandom&) { return std::min(std::max(x[0], x[1]), x[2]); }},
    {"mix", 3, "mix(a, b, t): from a to b", [](const float* x, SoundRandom&) { return x[0] + (x[1] - x[0]) * x[2]; }},
    {"step", 2, "step(edge, x): 0 before the edge, 1 after; smoothstep(from, to, x)", [](const float* x, SoundRandom&) { return x[1] < x[0] ? 0.0f : 1.0f; }},
    {"smoothstep", 3, "",
     [](const float* x, SoundRandom&) {
         const float k = x[1] == x[0] ? (x[2] < x[0] ? 0.0f : 1.0f) : std::clamp((x[2] - x[0]) / (x[1] - x[0]), 0.0f, 1.0f);
         return k * k * (3.0f - 2.0f * k);
     }},
    {"pow", 2, "pow(x, y)", [](const float* x, SoundRandom&) { return x[0] < 0.0f && x[1] != std::floor(x[1]) ? 0.0f : std::pow(x[0], x[1]); }},
    {"decay", 2, "decay(t, seconds): falls from 1 to 0.001 in that time", [](const float* x, SoundRandom&) { return x[0] < 0.0f ? 0.0f : std::exp(-6.9078f * x[0] / std::max(x[1], 1e-4f)); }},
    {"db", 1, "db(x): decibels as a gain; semi(x): semitones as a factor", [](const float* x, SoundRandom&) { return std::pow(10.0f, std::min(x[0], 120.0f) / 20.0f); }},
    {"semi", 1, "", [](const float* x, SoundRandom&) { return std::exp2(std::clamp(x[0], -240.0f, 240.0f) / 12.0f); }},
};
constexpr int kFunctionCount = static_cast<int>(sizeof(kFunctions) / sizeof(kFunctions[0]));

}  // namespace

// Recursive descent, by precedence.
struct FormulaParser {
    const char* p;
    std::vector<Formula::Step>& out;
    std::string error;
    int nesting = 0;
    using Op = Formula::Op;

    void skip() {
        while (std::isspace(static_cast<unsigned char>(*p))) ++p;
    }
    bool take(const char* token) {
        skip();
        const size_t n = std::strlen(token);
        if (std::strncmp(p, token, n) != 0) return false;
        p += n;
        return true;
    }
    void emit(Op op, uint8_t index = 0, float number = 0.0f) { out.push_back({op, index, number}); }
    bool fail(const std::string& why) {
        if (error.empty()) error = why;
        return false;
    }

    bool ternary() {
        if (++nesting > 100) return fail("it is nested too deeply");
        if (!logical()) return false;
        if (take("?")) {
            if (!ternary()) return false;
            if (!take(":")) return fail("a ':' is missing after '?'");
            if (!ternary()) return false;
            emit(Op::Select);
        }
        --nesting;
        return true;
    }
    bool logical() {
        if (!comparison()) return false;
        for (;;) {
            if (take("&&")) {
                if (!comparison()) return false;
                emit(Op::And);
            } else if (take("||")) {
                if (!comparison()) return false;
                emit(Op::Or);
            } else {
                return true;
            }
        }
    }
    bool comparison() {
        if (!sum()) return false;
        for (;;) {
            Op op;
            if (take("<=")) op = Op::LessEq;
            else if (take(">=")) op = Op::MoreEq;
            else if (take("==")) op = Op::Equal;
            else if (take("!=")) op = Op::Differs;
            else if (take("<")) op = Op::Less;
            else if (take(">")) op = Op::More;
            else return true;
            if (!sum()) return false;
            emit(op);
        }
    }
    bool sum() {
        if (!product()) return false;
        for (;;) {
            Op op;
            if (take("+")) op = Op::Add;
            else if (take("-")) op = Op::Sub;
            else return true;
            if (!product()) return false;
            emit(op);
        }
    }
    bool product() {
        if (!unary()) return false;
        for (;;) {
            Op op;
            if (take("*")) op = Op::Mul;
            else if (take("/")) op = Op::Div;
            else if (take("%")) op = Op::Mod;
            else return true;
            if (!unary()) return false;
            emit(op);
        }
    }
    bool unary() {
        if (++nesting > 100) return fail("it is nested too deeply");
        bool ok = true;
        skip();
        if (take("-")) {
            ok = unary();
            emit(Op::Neg);
        } else if (*p == '!' && p[1] != '=') {
            ++p;
            ok = unary();
            emit(Op::Not);
        } else if (take("+")) {
            ok = unary();
        } else {
            ok = value();
            if (ok && take("^")) {
                ok = unary();
                emit(Op::Pow);
            }
        }
        --nesting;
        return ok;
    }
    bool value() {
        skip();
        if (take("(")) return ternary() && (take(")") || fail("a ')' is missing"));
        if (std::isdigit(static_cast<unsigned char>(*p)) || *p == '.') {
            // (by hand: strtof reads the decimal point of the process's language)
            double v = 0.0, scale = 1.0;
            bool digits = false;
            for (; std::isdigit(static_cast<unsigned char>(*p)); ++p) v = v * 10.0 + (*p - '0'), digits = true;
            if (*p == '.')
                for (++p; std::isdigit(static_cast<unsigned char>(*p)); ++p) v += (*p - '0') * (scale *= 0.1), digits = true;
            if (!digits) return fail("a number is missing after '.'");
            if ((*p == 'e' || *p == 'E') && (std::isdigit(static_cast<unsigned char>(p[1])) || ((p[1] == '-' || p[1] == '+') && std::isdigit(static_cast<unsigned char>(p[2]))))) {
                ++p;
                const bool negative = *p == '-';
                if (*p == '-' || *p == '+') ++p;
                int e = 0;
                for (; std::isdigit(static_cast<unsigned char>(*p)); ++p) e = std::min(99, e * 10 + (*p - '0'));
                v *= std::pow(10.0, negative ? -e : e);
            }
            emit(Op::Number, 0, static_cast<float>(v));
            return true;
        }
        if (!std::isalpha(static_cast<unsigned char>(*p)) && *p != '_') return fail(*p ? std::string("unexpected '") + *p + "'" : std::string("something is missing at the end"));
        std::string name;
        for (; std::isalnum(static_cast<unsigned char>(*p)) || *p == '_'; ++p) name += *p;
        skip();
        if (*p == '(') {
            ++p;
            for (int f = 0; f < kFunctionCount; ++f) {
                if (name != kFunctions[f].name) continue;
                for (int k = 0; k < kFunctions[f].arguments; ++k) {
                    if (k && !take(",")) return fail(name + "() takes " + std::to_string(kFunctions[f].arguments) + " values");
                    if (!ternary()) return false;
                }
                if (!take(")")) return fail(name + "() takes " + std::to_string(kFunctions[f].arguments) + (kFunctions[f].arguments == 1 ? " value" : " values"));
                emit(Op::Call, static_cast<uint8_t>(f));
                return true;
            }
            return fail("there is no function " + name + "()");
        }
        if (name == "pi") return emit(Op::Number, 0, 3.14159265f), true;
        if (name == "tau") return emit(Op::Number, 0, kTau), true;
        for (const NameInfo& n : kNameInfos)
            if (name == n.name) return emit(Op::Load, n.index), true;
        return fail("unknown name '" + name + "'");
    }
};

bool Formula::compile(const std::string& text, std::string* error) {
    steps_.clear();
    FormulaParser parser{text.c_str(), steps_, {}, 0};
    bool ok = parser.ternary();
    parser.skip();
    if (ok && *parser.p) ok = parser.fail(std::string("unexpected '") + *parser.p + "'");
    // how deep the stack gets
    int depth = 0, deepest = 0;
    for (const Step& s : steps_) {
        switch (s.op) {
            case Op::Number:
            case Op::Load: ++depth; break;
            case Op::Neg:
            case Op::Not: break;
            case Op::Select: depth -= 2; break;
            case Op::Call: depth += 1 - kFunctions[s.index].arguments; break;
            default: --depth; break;
        }
        deepest = std::max(deepest, depth);
    }
    if (ok && deepest > kStack) ok = parser.fail("it is too long");
    if (!ok) {
        steps_.clear();
        if (error) *error = parser.error;
    }
    return ok;
}

float Formula::run(const float* names, SoundRandom& random) const {
    float stack[kStack + 1];
    int n = 0;
    for (const Step& s : steps_) {
        switch (s.op) {
            case Op::Number: stack[n++] = s.number; break;
            case Op::Load: stack[n++] = names[s.index]; break;
            case Op::Add: --n, stack[n - 1] += stack[n]; break;
            case Op::Sub: --n, stack[n - 1] -= stack[n]; break;
            case Op::Mul: --n, stack[n - 1] *= stack[n]; break;
            case Op::Div: --n, stack[n - 1] = stack[n] == 0.0f ? 0.0f : stack[n - 1] / stack[n]; break;
            case Op::Mod: --n, stack[n - 1] = stack[n] == 0.0f ? 0.0f : stack[n - 1] - stack[n] * std::floor(stack[n - 1] / stack[n]); break;
            case Op::Pow: --n, stack[n - 1] = stack[n - 1] < 0.0f && stack[n] != std::floor(stack[n]) ? 0.0f : std::pow(stack[n - 1], stack[n]); break;
            case Op::Neg: stack[n - 1] = -stack[n - 1]; break;
            case Op::Not: stack[n - 1] = stack[n - 1] == 0.0f ? 1.0f : 0.0f; break;
            case Op::Less: --n, stack[n - 1] = stack[n - 1] < stack[n] ? 1.0f : 0.0f; break;
            case Op::More: --n, stack[n - 1] = stack[n - 1] > stack[n] ? 1.0f : 0.0f; break;
            case Op::LessEq: --n, stack[n - 1] = stack[n - 1] <= stack[n] ? 1.0f : 0.0f; break;
            case Op::MoreEq: --n, stack[n - 1] = stack[n - 1] >= stack[n] ? 1.0f : 0.0f; break;
            case Op::Equal: --n, stack[n - 1] = stack[n - 1] == stack[n] ? 1.0f : 0.0f; break;
            case Op::Differs: --n, stack[n - 1] = stack[n - 1] != stack[n] ? 1.0f : 0.0f; break;
            case Op::And: --n, stack[n - 1] = stack[n - 1] != 0.0f && stack[n] != 0.0f ? 1.0f : 0.0f; break;
            case Op::Or: --n, stack[n - 1] = stack[n - 1] != 0.0f || stack[n] != 0.0f ? 1.0f : 0.0f; break;
            case Op::Select: n -= 2, stack[n - 1] = stack[n - 1] != 0.0f ? stack[n] : stack[n + 1]; break;
            case Op::Call: {
                const FunctionInfo& f = kFunctions[s.index];
                n -= f.arguments;
                stack[n] = f.call(stack + n, random);
                ++n;
                break;
            }
        }
    }
    return n > 0 ? stack[0] : 0.0f;
}

const std::vector<std::pair<std::string, std::string>>& Formula::help() {
    static const std::vector<std::pair<std::string, std::string>> list = [] {
        std::vector<std::pair<std::string, std::string>> out;
        for (const NameInfo& n : kNameInfos)
            if (*n.help) out.emplace_back(n.name, n.help);
        for (const FunctionInfo& f : kFunctions)
            if (*f.help) out.emplace_back(std::string(f.name) + "()", f.help);
        out.emplace_back("+ - * / % ^", "arithmetic (% and ^: remainder and power)");
        out.emplace_back("< > <= >= == != && || !", "comparisons give 1 or 0; condition ? then : else");
        out.emplace_back("pi, tau", "3.14159, 6.28319");
        return out;
    }();
    return list;
}

}  // namespace me::audio

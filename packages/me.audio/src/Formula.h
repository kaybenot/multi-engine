#pragma once
// The formulas of sound graphs: an expression compiled into a small program for a stack, run once per sample. Numbers,
// + - * / % ^, comparisons (1 or 0), && || !, a ? b : c, functions and names (see formulaHelp()).
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "SoundNodes.h"

namespace me::audio {

class Formula {
public:
    // The values a formula sees; `y` is what it gave for the last sample.
    enum Name : uint8_t { T, A, B, C, D, F, V, Gate, Rate, Y, Y2, kNames };

    bool compile(const std::string& text, std::string* error);
    // `names`: kNames values. `random`: its random numbers.
    float run(const float* names, SoundRandom& random) const;
    static const std::vector<std::pair<std::string, std::string>>& help();

private:
    friend struct FormulaParser;
    enum class Op : uint8_t { Number, Load, Add, Sub, Mul, Div, Mod, Pow, Neg, Not, Less, More, LessEq, MoreEq, Equal, Differs, And, Or, Select, Call };
    struct Step {
        Op op = Op::Number;
        uint8_t index = 0;  // Load: the name; Call: the function
        float number = 0.0f;
    };
    std::vector<Step> steps_;
    int depth_ = 0;
};

}  // namespace me::audio

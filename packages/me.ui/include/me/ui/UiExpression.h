#pragma once
// Bindings: small expressions evaluated every frame against the game (package me.ui).
//
//   Health.current / Health.max          a component field of the document's source entity
//   $gold >= 100                         a document variable (Ui.SetVar in C#, setVar actions)
//   #Volume.value * 100                  another element: value, checked, text, visible
//   event.Amount                         a field of the event a reaction runs for
//   clamp(Stamina.value, 0, 1)           functions: min max clamp round floor ceil abs lerp
//                                        upper lower len
//   $hp < 20 ? 'Low' : 'OK'              + - * / %  < <= > >= == !=  && || !  ?:  'text'
//
// A text template mixes text and expressions in braces, with an optional format after ':':
//
//   "HP {Health.current} / {Health.max}"   numbers: integers as is, others with up to 2 decimals
//   "{Health.current / Health.max:%}"      a percentage ("75%")
//   "{$speed:1} m/s"                       1 decimal
//   "{$time:t}"                            a duration as m:ss ("3:07")
//   "{{literal braces}}"
//   "{@menu.play}"                         a localized string (UiLocalization.h); a whole template "@menu.play"
//                                          is the same, and "@@..." at the start is a literal '@'
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace me::ui {

struct Value {
    bool isText = false;
    double number = 0.0;
    std::string text;

    static Value num(double v) {
        Value r;
        r.number = v;
        return r;
    }
    static Value str(std::string s) {
        Value r;
        r.isText = true;
        r.text = std::move(s);
        return r;
    }
    double asNumber() const;
    bool truthy() const { return isText ? !text.empty() : number != 0.0; }
    // Numbers: integers as is, others with up to 2 decimals (trailing zeros dropped).
    std::string asText() const;
};

// Formats a number: decimals >= 0 fixes them; -1 = asText() rules.
std::string formatNumber(double v, int decimals = -1);

// Where references are looked up ("Health.current", "$gold", "#Volume.value", "event.Amount").
class ExpressionScope {
public:
    virtual ~ExpressionScope() = default;
    // False when it does not exist (the expression then uses 0 / "").
    virtual bool lookup(std::string_view reference, Value& out) = 0;
    // Templates escape '<' in what they insert (rich text elements: a player's name cannot add tags), except
    // localized strings.
    virtual bool escapesMarkup() const { return false; }
};

class Expression {
public:
    Expression();
    ~Expression();
    Expression(const Expression&);
    Expression& operator=(const Expression&);
    Expression(Expression&&) noexcept;
    Expression& operator=(Expression&&) noexcept;

    // An empty text is an empty expression (evaluates to 0). False + error on a syntax error.
    bool parse(std::string_view text, std::string* error = nullptr);
    bool empty() const;
    Value evaluate(ExpressionScope& scope) const;
    // Every reference it reads (for tools: "which components does this binding use").
    std::vector<std::string> references() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class TextTemplate {
public:
    bool parse(std::string_view text, std::string* error = nullptr);
    bool empty() const { return parts_.empty(); }
    // True when it has no expressions (the text never changes).
    bool constant() const;
    std::string evaluate(ExpressionScope& scope) const;

private:
    struct Part {
        std::string literal;
        Expression expression;
        std::string key;        // a whole-text localization key ("@menu.play" -> "menu.play")
        bool trusted = false;   // reads only localized strings: never escaped
        bool isExpression = false;
        int decimals = -1;
        bool percent = false;
        bool time = false;
    };
    std::vector<Part> parts_;
};

}  // namespace me::ui

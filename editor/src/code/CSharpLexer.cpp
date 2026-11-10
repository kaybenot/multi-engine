#include "CSharpLexer.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace me::editor {

namespace {

constexpr uint8_t kNormal = 0;
constexpr uint8_t kBlockComment = 1;
constexpr uint8_t kVerbatim = 2;
constexpr uint8_t kRawBase = 8;  // kRawBase + n: inside a raw string closed by n quotes

constexpr std::array<std::string_view, 79> kKeywords = {
    "abstract", "as", "base", "bool", "byte", "char", "checked", "class", "const", "decimal", "default", "delegate", "double",
    "enum", "event", "explicit", "extern", "false", "fixed", "float", "implicit", "in", "int", "interface", "internal", "is",
    "lock", "long", "namespace", "new", "null", "object", "operator", "out", "override", "params", "private", "protected",
    "public", "readonly", "ref", "sbyte", "sealed", "short", "sizeof", "stackalloc", "static", "string", "struct", "this",
    "true", "typeof", "uint", "ulong", "unchecked", "unsafe", "ushort", "using", "virtual", "void", "volatile", "var", "dynamic",
    "async", "partial", "record", "get", "set", "init", "value", "where", "nameof", "global", "required", "scoped", "unmanaged",
    "notnull", "file", "with",
};
constexpr std::array<std::string_view, 17> kControl = {
    "if", "else", "switch", "case", "for", "foreach", "while", "do", "break", "continue", "return", "goto", "try", "catch",
    "finally", "throw", "yield",
};
constexpr std::array<std::string_view, 2> kControl2 = {"await", "when"};

bool isWordStart(unsigned char c) { return std::isalpha(c) || c == '_' || c >= 0x80; }
bool isWord(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

}  // namespace

bool isCSharpKeyword(std::string_view word) {
    return std::find(kKeywords.begin(), kKeywords.end(), word) != kKeywords.end() ||
           std::find(kControl.begin(), kControl.end(), word) != kControl.end() ||
           std::find(kControl2.begin(), kControl2.end(), word) != kControl2.end();
}

bool isIdentifierChar(char32_t c) { return (c < 0x80 && (std::isalnum(static_cast<int>(c)) || c == '_')) || c >= 0x80; }

uint8_t tokenizeCSharpLine(std::string_view s, uint8_t state, std::vector<Token>& out) {
    out.clear();
    const int n = static_cast<int>(s.size());
    int i = 0;
    auto push = [&](int a, int b, TokenKind k) {
        if (b > a) out.push_back({a, b, k});
    };

    // continue a multi-line construct
    if (state == kBlockComment) {
        size_t end = s.find("*/");
        if (end == std::string_view::npos) {
            push(0, n, TokenKind::Comment);
            return kBlockComment;
        }
        i = static_cast<int>(end) + 2;
        push(0, i, TokenKind::Comment);
        state = kNormal;
    } else if (state == kVerbatim) {
        int j = 0;
        while (j < n) {
            if (s[static_cast<size_t>(j)] == '"') {
                if (j + 1 < n && s[static_cast<size_t>(j) + 1] == '"') {
                    j += 2;
                    continue;
                }
                break;
            }
            ++j;
        }
        if (j >= n) {
            push(0, n, TokenKind::String);
            return kVerbatim;
        }
        i = j + 1;
        push(0, i, TokenKind::String);
        state = kNormal;
    } else if (state >= kRawBase) {
        const int quotes = state - kRawBase;
        std::string closing(static_cast<size_t>(quotes), '"');
        size_t end = s.find(closing);
        if (end == std::string_view::npos) {
            push(0, n, TokenKind::String);
            return state;
        }
        i = static_cast<int>(end) + quotes;
        push(0, i, TokenKind::String);
        state = kNormal;
    }

    // a preprocessor line
    {
        int k = i;
        while (k < n && (s[static_cast<size_t>(k)] == ' ' || s[static_cast<size_t>(k)] == '\t')) ++k;
        if (i == 0 && k < n && s[static_cast<size_t>(k)] == '#') {
            size_t comment = s.find("//", static_cast<size_t>(k));
            int end = comment == std::string_view::npos ? n : static_cast<int>(comment);
            push(k, end, TokenKind::Preprocessor);
            push(end, n, TokenKind::Comment);
            return kNormal;
        }
    }

    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(s[static_cast<size_t>(i)]);
        // comments
        if (c == '/' && i + 1 < n && s[static_cast<size_t>(i) + 1] == '/') {
            bool doc = i + 2 < n && s[static_cast<size_t>(i) + 2] == '/' && (i + 3 >= n || s[static_cast<size_t>(i) + 3] != '/');
            push(i, n, doc ? TokenKind::XmlDoc : TokenKind::Comment);
            return kNormal;
        }
        if (c == '/' && i + 1 < n && s[static_cast<size_t>(i) + 1] == '*') {
            size_t end = s.find("*/", static_cast<size_t>(i) + 2);
            if (end == std::string_view::npos) {
                push(i, n, TokenKind::Comment);
                return kBlockComment;
            }
            push(i, static_cast<int>(end) + 2, TokenKind::Comment);
            i = static_cast<int>(end) + 2;
            continue;
        }
        // strings: "..", @"..", $"..", $@"..", @$"..", """raw""", $"""raw"""
        if (c == '"' || ((c == '@' || c == '$') && i + 1 < n)) {
            int j = i;
            bool verbatim = false;
            while (j < n && (s[static_cast<size_t>(j)] == '@' || s[static_cast<size_t>(j)] == '$')) {
                if (s[static_cast<size_t>(j)] == '@') verbatim = true;
                ++j;
            }
            if (j < n && s[static_cast<size_t>(j)] == '"') {
                int quotes = 0;
                while (j + quotes < n && s[static_cast<size_t>(j + quotes)] == '"') ++quotes;
                if (quotes >= 3) {  // raw string literal
                    size_t end = s.find(std::string(static_cast<size_t>(quotes), '"'), static_cast<size_t>(j + quotes));
                    if (end == std::string_view::npos) {
                        push(i, n, TokenKind::String);
                        return static_cast<uint8_t>(kRawBase + std::min(quotes, 200));
                    }
                    push(i, static_cast<int>(end) + quotes, TokenKind::String);
                    i = static_cast<int>(end) + quotes;
                    continue;
                }
                int k = j + 1;
                if (verbatim) {
                    while (k < n) {
                        if (s[static_cast<size_t>(k)] == '"') {
                            if (k + 1 < n && s[static_cast<size_t>(k) + 1] == '"') {
                                k += 2;
                                continue;
                            }
                            break;
                        }
                        ++k;
                    }
                    if (k >= n) {
                        push(i, n, TokenKind::String);
                        return kVerbatim;
                    }
                    push(i, k + 1, TokenKind::String);
                    i = k + 1;
                    continue;
                }
                // regular: escapes highlighted
                int segment = i;
                while (k < n && s[static_cast<size_t>(k)] != '"') {
                    if (s[static_cast<size_t>(k)] == '\\' && k + 1 < n) {
                        push(segment, k, TokenKind::String);
                        push(k, k + 2, TokenKind::StringEscape);
                        k += 2;
                        segment = k;
                        continue;
                    }
                    ++k;
                }
                push(segment, std::min(k + 1, n), TokenKind::String);
                i = std::min(k + 1, n);
                continue;
            }
            if (c != '"' && c != '@' && c != '$') {
                ++i;
                continue;
            }
            if (c == '@' && j < n && isWordStart(static_cast<unsigned char>(s[static_cast<size_t>(j)]))) {
                // @identifier (a keyword used as a name)
                int k = j;
                while (k < n && isWord(static_cast<unsigned char>(s[static_cast<size_t>(k)]))) ++k;
                i = k;
                continue;
            }
            ++i;
            continue;
        }
        // char literal
        if (c == '\'') {
            int k = i + 1;
            while (k < n && s[static_cast<size_t>(k)] != '\'') k += s[static_cast<size_t>(k)] == '\\' ? 2 : 1;
            push(i, std::min(k + 1, n), TokenKind::String);
            i = std::min(k + 1, n);
            continue;
        }
        // numbers
        if (std::isdigit(c) || (c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(s[static_cast<size_t>(i) + 1])))) {
            int k = i;
            if (c == '0' && k + 1 < n && (s[static_cast<size_t>(k) + 1] == 'x' || s[static_cast<size_t>(k) + 1] == 'X' ||
                                          s[static_cast<size_t>(k) + 1] == 'b' || s[static_cast<size_t>(k) + 1] == 'B'))
                k += 2;
            while (k < n) {
                unsigned char d = static_cast<unsigned char>(s[static_cast<size_t>(k)]);
                if (std::isalnum(d) || d == '_' || d == '.') {
                    if (d == '.' && !(k + 1 < n && std::isdigit(static_cast<unsigned char>(s[static_cast<size_t>(k) + 1])))) break;
                    ++k;
                } else if ((d == '+' || d == '-') && (s[static_cast<size_t>(k) - 1] == 'e' || s[static_cast<size_t>(k) - 1] == 'E')) {
                    ++k;
                } else {
                    break;
                }
            }
            push(i, k, TokenKind::Number);
            i = k;
            continue;
        }
        // words
        if (isWordStart(c)) {
            int k = i;
            while (k < n && isWord(static_cast<unsigned char>(s[static_cast<size_t>(k)]))) ++k;
            std::string_view word = s.substr(static_cast<size_t>(i), static_cast<size_t>(k - i));
            if (std::find(kControl.begin(), kControl.end(), word) != kControl.end() ||
                std::find(kControl2.begin(), kControl2.end(), word) != kControl2.end())
                push(i, k, TokenKind::ControlKeyword);
            else if (std::find(kKeywords.begin(), kKeywords.end(), word) != kKeywords.end())
                push(i, k, TokenKind::Keyword);
            i = k;
            continue;
        }
        ++i;
    }
    return kNormal;
}

}  // namespace me::editor

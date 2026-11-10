#pragma once
// Fast line-by-line C# highlighting: keywords, comments, strings, numbers, preprocessor lines.
// It needs no compiler, so colors appear instantly; the language server's semantic tokens then
// add what only the compiler knows (types, methods, fields, locals, ...).
#include <cstdint>
#include <string_view>
#include <vector>

#include "CodeDocument.h"

namespace me::editor {

// state: 0 = normal code at the start of the line, others = inside a multi-line construct
// (block comment, verbatim string, raw string). Returns the state at the end of the line.
uint8_t tokenizeCSharpLine(std::string_view line, uint8_t state, std::vector<Token>& out);

bool isCSharpKeyword(std::string_view word);
bool isIdentifierChar(char32_t c);

}  // namespace me::editor

// Code editor: editing commands, completion, find / replace (see CodeEditor.h).
#include <algorithm>
#include <cctype>
#include <cstring>

#include "CSharpLexer.h"
#include "CodeEditor.h"
#include "me/editor/I18n.h"

namespace me::editor {
using Json = nlohmann::json;

namespace {

const Json& at(const Json& j, const char* key) {
    static const Json null;
    if (j.is_object()) {
        auto it = j.find(key);
        if (it != j.end()) return *it;
    }
    return null;
}

bool isWordByte(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

// Snippet text ("${1:Name} $0") -> plain text + where the first placeholder is (offsets).
std::string expandSnippet(const std::string& body, int& selectStart, int& selectEnd) {
    std::string out;
    selectStart = selectEnd = -1;
    int finalPos = -1;
    int firstIndex = 1000;
    for (size_t i = 0; i < body.size(); ++i) {
        char c = body[i];
        if (c == '\\' && i + 1 < body.size()) {
            out += body[++i];
            continue;
        }
        if (c == '$' && i + 1 < body.size()) {
            if (std::isdigit(static_cast<unsigned char>(body[i + 1]))) {
                size_t j = i + 1;
                int n = 0;
                while (j < body.size() && std::isdigit(static_cast<unsigned char>(body[j]))) n = n * 10 + (body[j++] - '0');
                if (n == 0) finalPos = static_cast<int>(out.size());
                else if (n < firstIndex) {
                    firstIndex = n;
                    selectStart = selectEnd = static_cast<int>(out.size());
                }
                i = j - 1;
                continue;
            }
            if (body[i + 1] == '{') {
                size_t colon = body.find(':', i);
                size_t close = body.find('}', i);
                if (close == std::string::npos) break;
                int n = std::atoi(body.c_str() + i + 2);
                std::string value = colon != std::string::npos && colon < close ? body.substr(colon + 1, close - colon - 1) : "";
                if (n == 0) finalPos = static_cast<int>(out.size());
                else if (n < firstIndex) {
                    firstIndex = n;
                    selectStart = static_cast<int>(out.size());
                    selectEnd = selectStart + static_cast<int>(value.size());
                }
                out += value;
                i = close;
                continue;
            }
        }
        out += c;
    }
    if (selectStart < 0) selectStart = selectEnd = finalPos >= 0 ? finalPos : static_cast<int>(out.size());
    return out;
}

// Offset in `text` (inserted at `start`) -> position.
TextPos offsetPos(TextPos start, const std::string& text, int offset) {
    TextPos p = start;
    for (int i = 0; i < offset && i < static_cast<int>(text.size()); ++i) {
        if (text[static_cast<size_t>(i)] == '\n') {
            ++p.line;
            p.column = 0;
        } else {
            ++p.column;
        }
    }
    return p;
}

// Fuzzy match of what was typed against a completion: prefix > word starts > subsequence.
int matchScore(const std::string& candidate, const std::string& typed) {
    if (typed.empty()) return 1;
    size_t ci = 0;
    int score = 0;
    bool prefix = true;
    for (size_t ti = 0; ti < typed.size(); ++ti) {
        char t = static_cast<char>(std::tolower(static_cast<unsigned char>(typed[ti])));
        bool found = false;
        while (ci < candidate.size()) {
            char c = candidate[ci];
            bool wordStart = ci == 0 || (std::isupper(static_cast<unsigned char>(c)) && !std::isupper(static_cast<unsigned char>(candidate[ci - 1]))) ||
                             candidate[ci - 1] == '_';
            if (std::tolower(static_cast<unsigned char>(c)) == t) {
                score += (ci == ti && prefix) ? 10 : wordStart ? 6 : 1;
                if (c == typed[ti]) score += 1;  // same case
                ++ci;
                found = true;
                break;
            }
            prefix = false;
            ++ci;
        }
        if (!found) return 0;
    }
    if (candidate.size() == typed.size()) score += 5;
    return score;
}

}  // namespace

// ============================================================================ cursor

void CodeEditor::setCursor(OpenDoc& d, TextPos p, bool select) {
    d.view.cursor = d.doc->clamp(p);
    if (!select) d.view.anchor = d.view.cursor;
    d.view.scrollToCursor = true;
    d.view.preferredX = -1;
}

TextPos CodeEditor::wordStart(const CodeDocument& doc, TextPos p) const {
    const std::string& l = doc.line(p.line);
    int c = p.column;
    while (c > 0 && isWordByte(static_cast<unsigned char>(l[static_cast<size_t>(c) - 1]))) --c;
    return {p.line, c};
}

TextPos CodeEditor::wordEnd(const CodeDocument& doc, TextPos p) const {
    const std::string& l = doc.line(p.line);
    int c = p.column;
    while (c < static_cast<int>(l.size()) && isWordByte(static_cast<unsigned char>(l[static_cast<size_t>(c)]))) ++c;
    return {p.line, c};
}

TextRange CodeEditor::wordAt(const CodeDocument& doc, TextPos p) const { return {wordStart(doc, p), wordEnd(doc, p)}; }

std::string CodeEditor::indentOf(const std::string& line) const {
    size_t n = 0;
    while (n < line.size() && (line[n] == ' ' || line[n] == '\t')) ++n;
    return line.substr(0, n);
}

std::optional<TextPos> CodeEditor::matchingBracket(CodeDocument& doc, TextPos p) const {
    static const std::string open = "([{", close = ")]}";
    auto inCode = [&](TextPos q) {
        for (const Token& t : doc.lexicalTokens(q.line))
            if (q.column >= t.start && q.column < t.end && (t.kind == TokenKind::String || t.kind == TokenKind::Comment || t.kind == TokenKind::XmlDoc))
                return false;
        return true;
    };
    for (TextPos at : {p, doc.prev(p)}) {
        char32_t c = doc.charAt(at);
        size_t o = open.find(static_cast<char>(c)), cl = close.find(static_cast<char>(c));
        if (c == 0 || c > 127 || (o == std::string::npos && cl == std::string::npos) || !inCode(at)) continue;
        const bool forward = o != std::string::npos;
        const char mine = static_cast<char>(c), other = forward ? close[o] : open[cl];
        int depth = 0;
        int steps = 0;
        TextPos q = at;
        while (steps++ < 200000) {
            TextPos nextPos = forward ? doc.next(q) : doc.prev(q);
            if (nextPos == q) break;
            q = nextPos;
            char32_t x = doc.charAt(q);
            if (x != static_cast<char32_t>(mine) && x != static_cast<char32_t>(other)) continue;
            if (!inCode(q)) continue;
            if (x == static_cast<char32_t>(mine)) ++depth;
            else if (depth-- == 0) return q;
        }
    }
    return std::nullopt;
}

// ============================================================================ typing

void CodeEditor::deleteSelection(OpenDoc& d) {
    if (d.view.cursor == d.view.anchor) return;
    TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
    d.doc->erase({a, b});
    d.view.cursor = d.view.anchor = a;
}

void CodeEditor::typeText(OpenDoc& d, const std::string& text) {
    CodeDocument& doc = *d.doc;
    const bool hadSelection = d.view.cursor != d.view.anchor;
    // overtype a closing bracket / quote that is already there
    if (!hadSelection && text.size() == 1 && std::strchr(")]}\"'", text[0]) && static_cast<char32_t>(text[0]) == doc.charAt(d.view.cursor)) {
        setCursor(d, doc.next(d.view.cursor), false);
        return;
    }
    // wrap a selection in brackets / quotes
    static const char* pairs[][2] = {{"(", ")"}, {"[", "]"}, {"{", "}"}, {"\"", "\""}};
    if (hadSelection && text.size() == 1)
        for (auto& pair : pairs)
            if (text == pair[0] && std::string_view(pair[0]) != "\"") {
                TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
                doc.beginEdit(selection(d));
                doc.insert(b, pair[1]);
                doc.insert(a, pair[0]);
                d.view.anchor = doc.next(a);
                d.view.cursor = b.line == a.line ? TextPos{b.line, b.column + 1} : b;
                doc.endEdit(selection(d));
                return;
            }

    doc.allowMerge(!hadSelection && text.size() == 1);
    doc.beginEdit(selection(d));
    deleteSelection(d);
    TextPos end = doc.insert(d.view.cursor, text);
    // close brackets / quotes as they open (when nothing word-like follows)
    if (text.size() == 1 && !hadSelection) {
        char32_t after = doc.charAt(end);
        const bool freeAfter = after == 0 || after == ' ' || after == ')' || after == ']' || after == '}' || after == ';' || after == ',';
        const char c = text[0];
        bool inString = false;
        for (const Token& t : doc.lexicalTokens(end.line))
            if (end.column - 1 >= t.start && end.column - 1 < t.end && (t.kind == TokenKind::String || t.kind == TokenKind::Comment || t.kind == TokenKind::XmlDoc))
                inString = true;
        if (freeAfter && !inString) {
            if (c == '(') doc.insert(end, ")");
            else if (c == '[') doc.insert(end, "]");
            else if (c == '{') doc.insert(end, "}");
        }
        if (c == '"' && freeAfter) {
            char32_t before = end.column >= 2 ? doc.charAt({end.line, end.column - 2}) : 0;
            if (before != '\\' && !isIdentifierChar(before) && before != '"') doc.insert(end, "\"");
        }
        // '}' on a line of its own goes back one level
        if (c == '}') {
            const std::string& line = doc.line(end.line);
            std::string indent = indentOf(line);
            if (indent.size() + 1 == line.size() && !indent.empty()) {
                size_t remove = std::min<size_t>(static_cast<size_t>(tabSize_), indent.size());
                if (indent.back() == '\t') remove = 1;
                doc.erase({{end.line, 0}, {end.line, static_cast<int>(remove)}});
                end.column -= static_cast<int>(remove);
            }
        }
    }
    d.view.cursor = d.view.anchor = end;
    d.view.scrollToCursor = true;
    d.view.preferredX = -1;
    doc.endEdit(selection(d));
}

void CodeEditor::insertNewline(OpenDoc& d) {
    CodeDocument& doc = *d.doc;
    doc.beginEdit(selection(d));
    deleteSelection(d);
    TextPos at = d.view.cursor;
    const std::string& line = doc.line(at.line);
    std::string indent = indentOf(line).substr(0, static_cast<size_t>(std::min<int>(static_cast<int>(indentOf(line).size()), at.column)));
    char before = 0;
    for (int c = at.column - 1; c >= 0; --c)
        if (line[static_cast<size_t>(c)] != ' ' && line[static_cast<size_t>(c)] != '\t') {
            before = line[static_cast<size_t>(c)];
            break;
        }
    char32_t after = doc.charAt(at);
    std::string unit(static_cast<size_t>(tabSize_), ' ');
    TextPos end;
    if (before == '{' && after == '}') {
        // {|} -> block with the caret inside
        end = doc.insert(at, "\n" + indent + unit);
        doc.insert(end, "\n" + indent);
    } else {
        std::string extra = (before == '{' || before == '(' || before == '[') ? unit : "";
        // the spaces after the caret move to the new line: drop them
        int spaces = 0;
        while (at.column + spaces < static_cast<int>(line.size()) && line[static_cast<size_t>(at.column + spaces)] == ' ') ++spaces;
        if (spaces > 0) doc.erase({at, {at.line, at.column + spaces}});
        end = doc.insert(at, "\n" + indent + extra);
        // a line that only had spaces before the caret: empty it
        if (doc.line(at.line).find_first_not_of(" \t") == std::string::npos && !doc.line(at.line).empty())
            doc.erase({{at.line, 0}, {at.line, static_cast<int>(doc.line(at.line).size())}});
    }
    d.view.cursor = d.view.anchor = end;
    d.view.scrollToCursor = true;
    d.view.preferredX = -1;
    doc.endEdit(selection(d));
}

void CodeEditor::backspace(OpenDoc& d, bool word) {
    CodeDocument& doc = *d.doc;
    if (d.view.cursor != d.view.anchor) {
        doc.beginEdit(selection(d));
        deleteSelection(d);
        doc.endEdit(selection(d));
        return;
    }
    TextPos at = d.view.cursor;
    TextPos from = doc.prev(at);
    if (word) {
        from = at;
        const std::string& l = doc.line(at.line);
        int c = at.column;
        while (c > 0 && l[static_cast<size_t>(c) - 1] == ' ') --c;
        if (c > 0 && isWordByte(static_cast<unsigned char>(l[static_cast<size_t>(c) - 1])))
            while (c > 0 && isWordByte(static_cast<unsigned char>(l[static_cast<size_t>(c) - 1]))) --c;
        else if (c > 0) --c;
        from = c == at.column ? doc.prev(at) : TextPos{at.line, c};
    } else {
        // in the indentation: back to the previous tab stop
        const std::string& l = doc.line(at.line);
        if (at.column > 0 && l.substr(0, static_cast<size_t>(at.column)).find_first_not_of(' ') == std::string::npos) {
            int stop = ((at.column - 1) / tabSize_) * tabSize_;
            from = {at.line, stop};
        }
        // between a pair: remove both
        char32_t left = doc.charAt(from), right = doc.charAt(at);
        if ((left == '(' && right == ')') || (left == '[' && right == ']') || (left == '{' && right == '}') || (left == '"' && right == '"')) {
            doc.beginEdit(selection(d));
            doc.erase({from, doc.next(at)});
            d.view.cursor = d.view.anchor = from;
            doc.endEdit(selection(d));
            return;
        }
    }
    doc.allowMerge(!word);
    doc.beginEdit(selection(d));
    doc.erase({from, at});
    d.view.cursor = d.view.anchor = from;
    d.view.scrollToCursor = true;
    d.view.preferredX = -1;
    doc.endEdit(selection(d));
}

void CodeEditor::deleteForward(OpenDoc& d, bool word) {
    CodeDocument& doc = *d.doc;
    if (d.view.cursor != d.view.anchor) {
        doc.beginEdit(selection(d));
        deleteSelection(d);
        doc.endEdit(selection(d));
        return;
    }
    TextPos at = d.view.cursor;
    TextPos to = doc.next(at);
    if (word) {
        const std::string& l = doc.line(at.line);
        int c = at.column;
        if (c < static_cast<int>(l.size()) && isWordByte(static_cast<unsigned char>(l[static_cast<size_t>(c)])))
            while (c < static_cast<int>(l.size()) && isWordByte(static_cast<unsigned char>(l[static_cast<size_t>(c)]))) ++c;
        while (c < static_cast<int>(l.size()) && l[static_cast<size_t>(c)] == ' ') ++c;
        if (c > at.column) to = {at.line, c};
    }
    doc.allowMerge(!word);
    doc.beginEdit(selection(d));
    doc.erase({at, to});
    doc.endEdit(selection(d));
}

void CodeEditor::indentLines(OpenDoc& d, bool outdent) {
    CodeDocument& doc = *d.doc;
    TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
    int last = b.line;
    if (b.column == 0 && b.line > a.line) --last;
    std::string unit(static_cast<size_t>(tabSize_), ' ');
    doc.beginEdit(selection(d));
    for (int l = a.line; l <= last; ++l) {
        const std::string& line = doc.line(l);
        if (outdent) {
            int remove = 0;
            while (remove < tabSize_ && remove < static_cast<int>(line.size()) && line[static_cast<size_t>(remove)] == ' ') ++remove;
            if (remove == 0 && !line.empty() && line[0] == '\t') remove = 1;
            if (remove == 0) continue;
            doc.erase({{l, 0}, {l, remove}});
            if (d.view.cursor.line == l) d.view.cursor.column = std::max(0, d.view.cursor.column - remove);
            if (d.view.anchor.line == l) d.view.anchor.column = std::max(0, d.view.anchor.column - remove);
        } else {
            if (line.empty() && a.line != last) continue;
            doc.insert({l, 0}, unit);
            if (d.view.cursor.line == l && (d.view.cursor.column > 0 || a.line != last || d.view.cursor == d.view.anchor)) d.view.cursor.column += tabSize_;
            if (d.view.anchor.line == l && (d.view.anchor.column > 0 || a.line != last || d.view.cursor == d.view.anchor)) d.view.anchor.column += tabSize_;
        }
    }
    doc.endEdit(selection(d));
}

void CodeEditor::toggleComment(OpenDoc& d) {
    CodeDocument& doc = *d.doc;
    TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
    int last = b.line;
    if (b.column == 0 && b.line > a.line) --last;
    // comment everything unless every non-empty line is already commented
    bool allCommented = true;
    size_t minIndent = std::string::npos;
    for (int l = a.line; l <= last; ++l) {
        const std::string& line = doc.line(l);
        size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        minIndent = std::min(minIndent, first);
        if (line.compare(first, 2, "//") != 0) allCommented = false;
    }
    if (minIndent == std::string::npos) return;
    doc.beginEdit(selection(d));
    for (int l = a.line; l <= last; ++l) {
        const std::string& line = doc.line(l);
        size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        if (allCommented) {
            int len = line.compare(first, 3, "// ") == 0 ? 3 : 2;
            doc.erase({{l, static_cast<int>(first)}, {l, static_cast<int>(first) + len}});
        } else {
            doc.insert({l, static_cast<int>(minIndent)}, "// ");
        }
    }
    d.view.cursor = doc.clamp(d.view.cursor);
    d.view.anchor = doc.clamp(d.view.anchor);
    doc.endEdit(selection(d));
}

void CodeEditor::moveLines(OpenDoc& d, int direction) {
    CodeDocument& doc = *d.doc;
    TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
    int first = a.line, last = b.line;
    if (b.column == 0 && b.line > a.line) --last;
    if ((direction < 0 && first == 0) || (direction > 0 && last >= doc.lineCount() - 1)) return;
    doc.beginEdit(selection(d));
    if (direction < 0) {
        std::string above = doc.line(first - 1);
        doc.erase({{first - 1, 0}, {first, 0}});
        doc.insert({last - 1, static_cast<int>(doc.line(last - 1).size())}, "\n" + above);
    } else {
        std::string below = doc.line(last + 1);
        doc.erase({{last, static_cast<int>(doc.line(last).size())}, {last + 1, static_cast<int>(doc.line(last + 1).size())}});
        doc.insert({first, 0}, below + "\n");
    }
    d.view.cursor.line += direction;
    d.view.anchor.line += direction;
    d.view.scrollToCursor = true;
    doc.endEdit(selection(d));
}

void CodeEditor::duplicate(OpenDoc& d) {
    CodeDocument& doc = *d.doc;
    doc.beginEdit(selection(d));
    if (d.view.cursor != d.view.anchor) {
        TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
        std::string text = doc.textIn({a, b});
        TextPos end = doc.insert(b, text);
        d.view.anchor = b;
        d.view.cursor = end;
    } else {
        int l = d.view.cursor.line;
        doc.insert({l, static_cast<int>(doc.line(l).size())}, "\n" + doc.line(l));
        d.view.cursor.line += 1;
        d.view.anchor = d.view.cursor;
    }
    doc.endEdit(selection(d));
}

void CodeEditor::deleteLines(OpenDoc& d) {
    CodeDocument& doc = *d.doc;
    TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
    doc.beginEdit(selection(d));
    if (b.line + 1 < doc.lineCount()) doc.erase({{a.line, 0}, {b.line + 1, 0}});
    else if (a.line > 0) doc.erase({{a.line - 1, static_cast<int>(doc.line(a.line - 1).size())}, {b.line, static_cast<int>(doc.line(b.line).size())}});
    else doc.erase({{0, 0}, {b.line, static_cast<int>(doc.line(b.line).size())}});
    setCursor(d, {std::min(a.line, doc.lineCount() - 1), std::min(a.column, static_cast<int>(doc.line(std::min(a.line, doc.lineCount() - 1)).size()))}, false);
    doc.endEdit(selection(d));
}

void CodeEditor::copy(OpenDoc& d, bool cut) {
    CodeDocument& doc = *d.doc;
    if (d.view.cursor != d.view.anchor) {
        ImGui::SetClipboardText(doc.textIn({d.view.cursor, d.view.anchor}).c_str());
        if (cut) {
            doc.beginEdit(selection(d));
            deleteSelection(d);
            doc.endEdit(selection(d));
        }
        return;
    }
    // nothing selected: the whole line
    int l = d.view.cursor.line;
    ImGui::SetClipboardText((doc.line(l) + "\n").c_str());
    if (cut) deleteLines(d);
}

void CodeEditor::paste(OpenDoc& d) {
    const char* clip = ImGui::GetClipboardText();
    if (!clip || !*clip) return;
    std::string text = clip;
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    // tabs become spaces, like everything typed here
    std::string tabs(static_cast<size_t>(tabSize_), ' ');
    for (size_t p; (p = text.find('\t')) != std::string::npos;) text.replace(p, 1, tabs);
    CodeDocument& doc = *d.doc;
    doc.beginEdit(selection(d));
    deleteSelection(d);
    d.view.cursor = doc.insert(d.view.cursor, text);
    d.view.anchor = d.view.cursor;
    d.view.scrollToCursor = true;
    doc.endEdit(selection(d));
}

size_t CodeEditor::DocumentUndo::undoCount() const {
    const OpenDoc* d = editor_.active();
    return d ? d->doc->undoCount() : 0;
}

size_t CodeEditor::DocumentUndo::redoCount() const {
    const OpenDoc* d = editor_.active();
    return d ? d->doc->redoCount() : 0;
}

std::string CodeEditor::DocumentUndo::undoName(size_t i) const {
    const OpenDoc* d = editor_.active();
    if (!d || i >= d->doc->undoCount()) return {};
    return d->doc->undoIsTyping(i) ? tr("Typing") : tr("Edit Text");
}

std::string CodeEditor::DocumentUndo::redoName(size_t i) const {
    const OpenDoc* d = editor_.active();
    if (!d || i >= d->doc->redoCount()) return {};
    return d->doc->redoIsTyping(i) ? tr("Typing") : tr("Edit Text");
}

bool CodeEditor::DocumentUndo::undo() {
    OpenDoc* d = editor_.active();
    if (!d || !d->doc->canUndo()) return false;
    editor_.undo(*d, false);
    return true;
}

bool CodeEditor::DocumentUndo::redo() {
    OpenDoc* d = editor_.active();
    if (!d || !d->doc->canRedo()) return false;
    editor_.undo(*d, true);
    return true;
}

std::string CodeEditor::DocumentUndo::fingerprint() const {
    const OpenDoc* d = editor_.active();
    return d ? d->doc->text() : std::string();
}

void CodeEditor::undo(OpenDoc& d, bool redo) {
    CodeDocument::Selection s;
    if (redo ? d.doc->redo(s) : d.doc->undo(s)) {
        d.view.cursor = d.doc->clamp(s.cursor);
        d.view.anchor = d.doc->clamp(s.anchor);
        d.view.scrollToCursor = true;
    }
}

// ============================================================================ completion

void CodeEditor::triggerCompletion(bool invoked, const std::string& triggerChar) {
    OpenDoc* d = active();
    if (!d || !d->doc->isCSharp() || !lsp_ || !lsp_->ready()) return;
    if (completionRequest_) lsp_->cancel(completionRequest_);
    syncDocuments();  // the server must have the character just typed
    TextPos start = wordStart(*d->doc, d->view.cursor);
    Json context = invoked ? Json{{"triggerKind", 1}} : Json{{"triggerKind", 2}, {"triggerCharacter", triggerChar}};
    if (!invoked && triggerChar.empty()) context = {{"triggerKind", 1}};
    const std::filesystem::path file = d->doc->path();
    completionRequest_ = lsp_->request("textDocument/completion", {{"textDocument", textDocument(*d)}, {"position", position(d->view.cursor)}, {"context", context}},
                                       [this, file, start](const Json& result, const Json*) {
                                           completionRequest_ = 0;
                                           OpenDoc* doc = active();
                                           if (!doc || doc->doc->path() != file || doc->view.cursor.line != start.line || doc->view.cursor < start) return;
                                           const Json& items = result.is_array() ? result : at(result, "items");
                                           completionItems_.clear();
                                           if (items.is_array())
                                               for (const Json& j : items) {
                                                   CompletionItem item;
                                                   item.label = j.value("label", "");
                                                   item.detail = j.value("detail", "");
                                                   item.filter = j.value("filterText", item.label);
                                                   item.sort = j.value("sortText", item.label);
                                                   item.kind = j.value("kind", 1);
                                                   item.snippet = j.value("insertTextFormat", 1) == 2;
                                                   item.complex = at(at(j, "data"), "complex").is_boolean() && at(at(j, "data"), "complex").get<bool>();
                                                   const Json& edit = at(j, "textEdit");
                                                   item.insert = edit.is_object() ? edit.value("newText", item.label) : j.value("insertText", item.label);
                                                   item.range = edit.is_object() ? toRange(at(edit, "range")) : TextRange{start, start};
                                                   item.raw = j;
                                                   completionItems_.push_back(std::move(item));
                                               }
                                           completionStart_ = start;
                                           completionOpen_ = !completionItems_.empty();
                                           completionSelected_ = 0;
                                           completionDocFor_ = -1;
                                           filterCompletion();
                                       });
}

void CodeEditor::filterCompletion() {
    OpenDoc* d = active();
    if (!d || !completionOpen_) return;
    TextPos cursor = d->view.cursor;
    if (cursor.line != completionStart_.line || cursor < completionStart_) {
        closeCompletion();
        return;
    }
    std::string typed = d->doc->textIn({completionStart_, cursor});
    for (char c : typed)
        if (!isWordByte(static_cast<unsigned char>(c))) {
            closeCompletion();
            return;
        }
    completionShown_.clear();
    for (size_t i = 0; i < completionItems_.size(); ++i) {
        int score = matchScore(completionItems_[i].filter, typed);
        completionItems_[i].score = score;
        if (score > 0) completionShown_.push_back(static_cast<int>(i));
    }
    std::stable_sort(completionShown_.begin(), completionShown_.end(), [&](int a, int b) {
        const CompletionItem& x = completionItems_[static_cast<size_t>(a)];
        const CompletionItem& y = completionItems_[static_cast<size_t>(b)];
        if (!typed.empty() && x.score != y.score) return x.score > y.score;
        return x.sort < y.sort;
    });
    if (completionShown_.empty()) {
        closeCompletion();
        return;
    }
    // what the server preselects (e.g. the type after `new`), else the best match
    completionSelected_ = 0;
    if (typed.empty())
        for (size_t i = 0; i < completionShown_.size(); ++i)
            if (completionItems_[static_cast<size_t>(completionShown_[i])].raw.value("preselect", false)) {
                completionSelected_ = static_cast<int>(i);
                break;
            }
    completionScroll_ = true;
}

void CodeEditor::closeCompletion() {
    completionOpen_ = false;
    completionShown_.clear();
    completionDocFor_ = -1;
    if (completionRequest_ && lsp_) lsp_->cancel(completionRequest_);
    completionRequest_ = 0;
}

void CodeEditor::acceptCompletion() {
    OpenDoc* d = active();
    if (!d || !completionOpen_ || completionShown_.empty()) return;
    CompletionItem item = completionItems_[static_cast<size_t>(completionShown_[static_cast<size_t>(completionSelected_)])];
    closeCompletion();
    CodeDocument& doc = *d->doc;
    TextRange range{completionStart_, d->view.cursor};

    if (item.complex && lsp_ && lsp_->ready()) {
        // the server computes the full edit (override bodies, snippets, usings)
        syncDocuments();
        const std::filesystem::path file = doc.path();
        const int version = doc.version();
        pendingCommit_ = lsp_->request("multiEngine/completionEdit", {{"textDocument", textDocument(*d)}, {"position", position(d->view.cursor)}, {"item", item.raw}},
                                       [this, file, version, range, item](const Json& result, const Json*) {
                                           pendingCommit_ = 0;
                                           OpenDoc* doc = find(file);
                                           if (!doc || doc->doc->version() != version) return;
                                           if (!result.is_object()) {
                                               // fall back to the plain text
                                               doc->doc->beginEdit(selection(*doc));
                                               setCursor(*doc, doc->doc->replace(range, item.insert), false);
                                               doc->doc->endEdit(selection(*doc));
                                               return;
                                           }
                                           const Json& caret = at(result, "caret");
                                           applyTextEdits(*doc, at(result, "edits"), true);
                                           if (caret.is_object()) setCursor(*doc, toPos(caret), false);
                                       });
        return;
    }

    doc.beginEdit(selection(*d));
    if (item.snippet) {
        int selStart = 0, selEnd = 0;
        // re-indent the snippet's lines to the current line
        std::string indent = indentOf(doc.line(range.start.line));
        std::string body = item.insert;
        for (size_t p = 0; (p = body.find('\n', p)) != std::string::npos; p += 1 + indent.size()) body.insert(p + 1, indent);
        std::string text = expandSnippet(body, selStart, selEnd);
        TextPos start = std::min(range.start, item.range.start);
        doc.replace({start, d->view.cursor}, text);
        d->view.anchor = offsetPos(start, text, selStart);
        d->view.cursor = offsetPos(start, text, selEnd);
        // e.g. "using MultiEngine;" on top (applied last: it shifts lines)
        const Json& extra = at(item.raw, "additionalTextEdits");
        if (extra.is_array() && !extra.empty()) {
            int before = doc.lineCount();
            applyTextEdits(*d, extra, false);
            int added = doc.lineCount() - before;
            d->view.cursor.line += added;
            d->view.anchor.line += added;
        }
    } else {
        TextPos end = doc.replace(range, item.insert);
        d->view.cursor = d->view.anchor = end;
    }
    d->view.scrollToCursor = true;
    doc.endEdit(selection(*d));
    // a method: its parameters right away when the user types '('
}

// ============================================================================ find / replace

std::vector<TextRange> CodeEditor::findAll(const CodeDocument& doc) const {
    std::vector<TextRange> out;
    std::string needle = findBuffer_;
    if (needle.empty()) return out;
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    if (!findCase_) needle = lower(needle);
    for (int l = 0; l < doc.lineCount(); ++l) {
        std::string line = findCase_ ? doc.line(l) : lower(doc.line(l));
        for (size_t p = line.find(needle); p != std::string::npos; p = line.find(needle, p + std::max<size_t>(1, needle.size()))) {
            if (findWord_) {
                bool left = p == 0 || !isWordByte(static_cast<unsigned char>(line[p - 1]));
                bool right = p + needle.size() >= line.size() || !isWordByte(static_cast<unsigned char>(line[p + needle.size()]));
                if (!left || !right) continue;
            }
            out.push_back({{l, static_cast<int>(p)}, {l, static_cast<int>(p + needle.size())}});
            if (out.size() > 20000) return out;
        }
    }
    return out;
}

void CodeEditor::findNext(bool backwards, bool fromSelection) {
    OpenDoc* d = active();
    if (!d) return;
    auto matches = findAll(*d->doc);
    if (matches.empty()) {
        status_ = tr("Not found");
        statusTime_ = time_;
        return;
    }
    TextPos from = backwards ? std::min(d->view.cursor, d->view.anchor) : (fromSelection ? std::max(d->view.cursor, d->view.anchor) : d->view.cursor);
    const TextRange* hit = nullptr;
    if (!backwards) {
        for (const TextRange& m : matches)
            if (m.start >= from) {
                hit = &m;
                break;
            }
        if (!hit) hit = &matches.front();
    } else {
        for (auto it = matches.rbegin(); it != matches.rend(); ++it)
            if (it->start < from) {
                hit = &*it;
                break;
            }
        if (!hit) hit = &matches.back();
    }
    d->view.anchor = hit->start;
    d->view.cursor = hit->end;
    d->view.scrollToCursor = true;
    d->view.centerCursor = true;
}

void CodeEditor::replaceOne() {
    OpenDoc* d = active();
    if (!d) return;
    TextRange sel{std::min(d->view.cursor, d->view.anchor), std::max(d->view.cursor, d->view.anchor)};
    for (const TextRange& m : findAll(*d->doc))
        if (m.start == sel.start && m.end == sel.end) {
            d->doc->beginEdit(selection(*d));
            TextPos end = d->doc->replace(sel, replaceBuffer_);
            d->view.cursor = d->view.anchor = end;
            d->doc->endEdit(selection(*d));
            break;
        }
    findNext(false, false);
}

void CodeEditor::replaceAll() {
    OpenDoc* d = active();
    if (!d) return;
    auto matches = findAll(*d->doc);
    if (matches.empty()) return;
    d->doc->beginEdit(selection(*d));
    for (auto it = matches.rbegin(); it != matches.rend(); ++it) d->doc->replace(*it, replaceBuffer_);
    d->view.cursor = d->doc->clamp(d->view.cursor);
    d->view.anchor = d->view.cursor;
    d->doc->endEdit(selection(*d));
    status_ = trf("Replaced {} occurrences", matches.size());
    statusTime_ = time_;
}

}  // namespace me::editor

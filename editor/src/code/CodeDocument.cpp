#include "CodeDocument.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "CSharpLexer.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Where text inserted at `start` ends.
TextPos endOf(TextPos start, std::string_view text) {
    size_t nl = text.rfind('\n');
    if (nl == std::string_view::npos) return {start.line, start.column + static_cast<int>(text.size())};
    int lines = static_cast<int>(std::count(text.begin(), text.end(), '\n'));
    return {start.line + lines, static_cast<int>(text.size() - nl - 1)};
}

// Length of the UTF-8 sequence starting with byte c.
int utf8Length(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

}  // namespace

// ============================================================================ files

bool CodeDocument::load(const fs::path& file, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + pathToUtf8(file);
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string data = ss.str();
    bom_ = data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF && static_cast<unsigned char>(data[1]) == 0xBB &&
           static_cast<unsigned char>(data[2]) == 0xBF;
    if (bom_) data.erase(0, 3);
    crlf_ = data.find("\r\n") != std::string::npos;
    path_ = file;
    const std::string ext = file.extension().string();
    csharp_ = ext == ".cs" || ext == ".csx";
    std::error_code ec;
    diskTime_ = fs::last_write_time(file, ec);
    setText(data);
    undo_.clear();
    undoIndex_ = savedIndex_ = 0;
    dirtyWithoutUndo_ = false;
    return true;
}

void CodeDocument::setText(std::string_view text) {
    lines_.clear();
    size_t start = 0;
    while (true) {
        size_t nl = text.find('\n', start);
        std::string_view l = text.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        if (!l.empty() && l.back() == '\r') l.remove_suffix(1);
        lines_.emplace_back(l);
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    if (lines_.empty()) lines_.emplace_back();
    lineState_.assign(lines_.size() + 1, 0);
    lexical_.assign(lines_.size(), {});
    semantic_.assign(lines_.size(), {});
    dirtyFrom_ = 0;
    diagnostics.clear();
    ++version_;
    changes_.clear();
    dirtyWithoutUndo_ = true;
}

bool CodeDocument::save(std::string* error) {
    const char* eol = crlf_ ? "\r\n" : "\n";
    std::string data;
    if (bom_) data = "\xEF\xBB\xBF";
    for (size_t i = 0; i < lines_.size(); ++i) {
        data += lines_[i];
        if (i + 1 < lines_.size()) data += eol;
    }
    // write next to the file, then replace it: a crash never leaves half a file
    fs::path temp = path_;
    temp += ".saving";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "cannot write " + pathToUtf8(path_);
            return false;
        }
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!out) {
            if (error) *error = "cannot write " + pathToUtf8(path_);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(temp, path_, ec);
    if (ec) {
        fs::remove(temp, ec);
        if (error) *error = "cannot replace " + pathToUtf8(path_) + ": " + ec.message();
        return false;
    }
    diskTime_ = fs::last_write_time(path_, ec);
    savedIndex_ = undoIndex_;
    dirtyWithoutUndo_ = false;
    return true;
}

std::string CodeDocument::fileName() const { return pathToUtf8(path_.filename()); }

// ============================================================================ text

std::string CodeDocument::text() const {
    std::string out;
    for (size_t i = 0; i < lines_.size(); ++i) {
        out += lines_[i];
        if (i + 1 < lines_.size()) out += '\n';
    }
    return out;
}

TextPos CodeDocument::clamp(TextPos p) const {
    p.line = std::clamp(p.line, 0, lineCount() - 1);
    p.column = std::clamp(p.column, 0, static_cast<int>(lines_[static_cast<size_t>(p.line)].size()));
    return p;
}

std::string CodeDocument::textIn(TextRange range) const {
    TextPos a = clamp(std::min(range.start, range.end)), b = clamp(std::max(range.start, range.end));
    if (a.line == b.line) return lines_[static_cast<size_t>(a.line)].substr(static_cast<size_t>(a.column), static_cast<size_t>(b.column - a.column));
    std::string out = lines_[static_cast<size_t>(a.line)].substr(static_cast<size_t>(a.column));
    for (int l = a.line + 1; l < b.line; ++l) out += "\n" + lines_[static_cast<size_t>(l)];
    out += "\n" + lines_[static_cast<size_t>(b.line)].substr(0, static_cast<size_t>(b.column));
    return out;
}

TextPos CodeDocument::next(TextPos p) const {
    p = clamp(p);
    const std::string& l = lines_[static_cast<size_t>(p.line)];
    if (p.column < static_cast<int>(l.size())) return {p.line, std::min(static_cast<int>(l.size()), p.column + utf8Length(static_cast<unsigned char>(l[static_cast<size_t>(p.column)])))};
    if (p.line + 1 < lineCount()) return {p.line + 1, 0};
    return p;
}

TextPos CodeDocument::prev(TextPos p) const {
    p = clamp(p);
    if (p.column > 0) {
        const std::string& l = lines_[static_cast<size_t>(p.line)];
        int c = p.column - 1;
        while (c > 0 && (static_cast<unsigned char>(l[static_cast<size_t>(c)]) & 0xC0) == 0x80) --c;
        return {p.line, c};
    }
    if (p.line > 0) return {p.line - 1, static_cast<int>(lines_[static_cast<size_t>(p.line) - 1].size())};
    return p;
}

char32_t CodeDocument::charAt(TextPos p) const {
    if (p.line < 0 || p.line >= lineCount()) return 0;
    const std::string& l = lines_[static_cast<size_t>(p.line)];
    if (p.column < 0 || p.column >= static_cast<int>(l.size())) return 0;
    const unsigned char* s = reinterpret_cast<const unsigned char*>(l.data()) + p.column;
    int len = std::min(utf8Length(*s), static_cast<int>(l.size()) - p.column);
    if (len == 1) return *s;
    char32_t c = *s & (0xFF >> (len + 1));
    for (int i = 1; i < len; ++i) c = (c << 6) | (s[i] & 0x3F);
    return c;
}

// ============================================================================ editing

TextPos CodeDocument::rawInsert(TextPos at, std::string_view text) {
    at = clamp(at);
    std::string clean;
    clean.reserve(text.size());
    for (char c : text)
        if (c != '\r') clean += c;
    if (clean.empty()) return at;

    std::string& l = lines_[static_cast<size_t>(at.line)];
    std::string tail = l.substr(static_cast<size_t>(at.column));
    l.erase(static_cast<size_t>(at.column));
    size_t start = 0;
    int line = at.line;
    size_t nl = clean.find('\n');
    if (nl == std::string::npos) {
        l += clean;
        l += tail;
    } else {
        l += clean.substr(0, nl);
        start = nl + 1;
        std::vector<std::string> added;
        while (true) {
            nl = clean.find('\n', start);
            if (nl == std::string::npos) {
                added.push_back(clean.substr(start) + tail);
                break;
            }
            added.push_back(clean.substr(start, nl - start));
            start = nl + 1;
        }
        lines_.insert(lines_.begin() + line + 1, added.begin(), added.end());
    }
    TextPos end = endOf(at, clean);
    changes_.push_back({{at, at}, clean});
    linesChanged(at.line, at.line, end.line);
    shiftMarkers(at, at, end);
    ++version_;
    return end;
}

std::string CodeDocument::rawErase(TextRange range) {
    TextPos a = clamp(std::min(range.start, range.end)), b = clamp(std::max(range.start, range.end));
    if (a == b) return {};
    std::string removed = textIn({a, b});
    std::string& first = lines_[static_cast<size_t>(a.line)];
    std::string tail = lines_[static_cast<size_t>(b.line)].substr(static_cast<size_t>(b.column));
    first.erase(static_cast<size_t>(a.column));
    first += tail;
    if (b.line > a.line) lines_.erase(lines_.begin() + a.line + 1, lines_.begin() + b.line + 1);
    changes_.push_back({{a, b}, ""});
    linesChanged(a.line, b.line, a.line);
    shiftMarkers(a, b, a);
    ++version_;
    return removed;
}

void CodeDocument::linesChanged(int firstLine, int oldLastLine, int newLastLine) {
    const int removed = oldLastLine - firstLine, added = newLastLine - firstLine;
    auto fix = [&](auto& v, auto empty) {
        if (removed > 0) v.erase(v.begin() + firstLine + 1, v.begin() + firstLine + 1 + removed);
        if (added > 0) v.insert(v.begin() + firstLine + 1, static_cast<size_t>(added), empty);
    };
    fix(lexical_, std::vector<Token>());
    fix(semantic_, std::vector<Token>());
    fix(lineState_, uint8_t(0));
    for (int l = firstLine; l <= newLastLine && l < static_cast<int>(semantic_.size()); ++l) semantic_[static_cast<size_t>(l)].clear();
    dirtyFrom_ = std::min(dirtyFrom_, firstLine);
}

void CodeDocument::shiftMarkers(TextPos at, TextPos oldEnd, TextPos newEnd) {
    auto shift = [&](TextPos& p) {
        if (p < at) return;
        if (p < oldEnd) {
            p = newEnd;
            return;
        }
        if (p.line == oldEnd.line) p = {newEnd.line, newEnd.column + (p.column - oldEnd.column)};
        else p.line += newEnd.line - oldEnd.line;
    };
    for (Diagnostic& d : diagnostics) {
        shift(d.range.start);
        shift(d.range.end);
    }
}

void CodeDocument::beginEdit(const Selection& before) {
    if (editDepth_++ == 0) {
        current_ = UndoStep{};
        current_.before = before;
    }
}

void CodeDocument::endEdit(const Selection& after) {
    if (editDepth_ == 0 || --editDepth_ > 0) return;
    current_.after = after;
    current_.time = now();
    if (current_.edits.empty()) return;
    const bool single = current_.edits.size() == 1;
    const Edit& e = current_.edits[0];
    current_.typing = mergeAllowed_ && single && e.removed.empty() && e.inserted.find('\n') == std::string::npos;
    const bool backspacing = mergeAllowed_ && single && e.inserted.empty() && e.removed.find('\n') == std::string::npos;
    mergeAllowed_ = false;

    if (undoIndex_ < static_cast<int>(undo_.size())) {
        undo_.resize(static_cast<size_t>(undoIndex_));
        if (savedIndex_ > undoIndex_) savedIndex_ = -1;  // the saved state is gone for good
    }
    // join a run of typing (or of deleting) into the previous step
    if (undoIndex_ > 0 && undoIndex_ != savedIndex_) {
        UndoStep& prev = undo_.back();
        const Edit& last = prev.edits.back();
        const bool recent = current_.time - prev.time < 1.5;
        if (recent && current_.typing && prev.typing && e.start == endOf(last.start, last.inserted) && e.inserted != " " && last.inserted != " ") {
            prev.edits.push_back(e);
            prev.after = current_.after;
            prev.time = current_.time;
            return;
        }
        if (recent && backspacing && prev.edits.size() >= 1 && last.inserted.empty() && !prev.typing &&
            (endOf(e.start, e.removed) == last.start || e.start == last.start)) {
            prev.edits.push_back(e);
            prev.after = current_.after;
            prev.time = current_.time;
            return;
        }
    }
    undo_.push_back(std::move(current_));
    undoIndex_ = static_cast<int>(undo_.size());
}

TextPos CodeDocument::insert(TextPos at, std::string_view text) {
    const bool implicit = editDepth_ == 0;
    if (implicit) beginEdit({at, at});
    at = clamp(at);
    TextPos end = rawInsert(at, text);
    std::string inserted = textIn({at, end});
    if (!inserted.empty()) current_.edits.push_back({at, {}, inserted});
    if (implicit) endEdit({end, end});
    return end;
}

void CodeDocument::erase(TextRange range) {
    TextPos a = clamp(std::min(range.start, range.end)), b = clamp(std::max(range.start, range.end));
    if (a == b) return;
    const bool implicit = editDepth_ == 0;
    if (implicit) beginEdit({b, b});
    std::string removed = rawErase({a, b});
    current_.edits.push_back({a, removed, {}});
    if (implicit) endEdit({a, a});
}

TextPos CodeDocument::replace(TextRange range, std::string_view text) {
    TextPos a = clamp(std::min(range.start, range.end));
    const bool implicit = editDepth_ == 0;
    if (implicit) beginEdit({a, a});
    erase(range);
    TextPos end = insert(a, text);
    if (implicit) endEdit({end, end});
    return end;
}

bool CodeDocument::undo(Selection& selection) {
    if (!canUndo()) return false;
    UndoStep& step = undo_[static_cast<size_t>(--undoIndex_)];
    for (auto it = step.edits.rbegin(); it != step.edits.rend(); ++it) {
        rawErase({it->start, endOf(it->start, it->inserted)});
        rawInsert(it->start, it->removed);
    }
    selection = step.before;
    return true;
}

bool CodeDocument::redo(Selection& selection) {
    if (!canRedo()) return false;
    UndoStep& step = undo_[static_cast<size_t>(undoIndex_++)];
    for (const Edit& e : step.edits) {
        rawErase({e.start, endOf(e.start, e.removed)});
        rawInsert(e.start, e.inserted);
    }
    selection = step.after;
    return true;
}

std::vector<CodeDocument::Change> CodeDocument::takeChanges() {
    std::vector<Change> out;
    out.swap(changes_);
    return out;
}

// ============================================================================ colors

void CodeDocument::retokenizeFrom(int line) {
    if (!csharp_) return;
    for (int l = dirtyFrom_; l <= line && l < lineCount(); ++l) {
        uint8_t end = tokenizeCSharpLine(lines_[static_cast<size_t>(l)], lineState_[static_cast<size_t>(l)], lexical_[static_cast<size_t>(l)]);
        lineState_[static_cast<size_t>(l) + 1] = end;
    }
    dirtyFrom_ = std::max(dirtyFrom_, line + 1);
}

const std::vector<Token>& CodeDocument::lexicalTokens(int line) {
    if (line >= dirtyFrom_) retokenizeFrom(line);
    return lexical_[static_cast<size_t>(line)];
}

void CodeDocument::setSemanticTokens(int version, std::vector<std::vector<Token>> perLine) {
    if (version != version_) return;
    perLine.resize(lines_.size());
    semantic_ = std::move(perLine);
}

const std::vector<Token>& CodeDocument::semanticTokens(int line) const {
    static const std::vector<Token> none;
    return line >= 0 && line < static_cast<int>(semantic_.size()) ? semantic_[static_cast<size_t>(line)] : none;
}

}  // namespace me::editor

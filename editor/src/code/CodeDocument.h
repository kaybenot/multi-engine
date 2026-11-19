#pragma once
// A text file open in the code editor: its lines (UTF-8), undo / redo, syntax colors (lexical
// from CSharpLexer, refined by the language server's semantic tokens) and diagnostics.
//
// Positions are (line, byte column), exactly what the language server uses (UTF-8 positions),
// so nothing is converted between the two.
#include <compare>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace me::editor {

struct TextPos {
    int line = 0;
    int column = 0;  // byte offset in the line
    auto operator<=>(const TextPos&) const = default;
};

struct TextRange {
    TextPos start, end;
    bool empty() const { return start == end; }
    bool contains(TextPos p) const { return start <= p && p < end; }
};

// What a piece of text is, for its color.
enum class TokenKind : uint8_t {
    Default,
    Keyword,
    ControlKeyword,
    Comment,
    XmlDoc,
    String,
    StringEscape,
    Number,
    Preprocessor,
    Excluded,
    Operator,
    // semantic (from the language server)
    Namespace,
    Class,
    Struct,
    Interface,
    Enum,
    Delegate,
    TypeParameter,
    Method,
    Property,
    Field,
    Constant,
    EnumMember,
    Event,
    Local,
    Parameter,
    Label,
    Count,
};

struct Token {
    int start = 0;  // byte columns in the line
    int end = 0;
    TokenKind kind = TokenKind::Default;
};

struct Diagnostic {
    TextRange range;
    int severity = 1;  // 1 error, 2 warning, 3 info, 4 hint
    std::string code;
    std::string message;
    std::string source;
    std::string href;   // documentation of the rule
    bool unnecessary = false;
    bool deprecated = false;
};

class CodeDocument {
public:
    // One edit as the language server wants it: range in the text before the edit.
    struct Change {
        TextRange range;
        std::string text;
    };
    // The selection to restore with an undo step.
    struct Selection {
        TextPos cursor, anchor;
    };

    bool load(const std::filesystem::path& file, std::string* error = nullptr);
    bool save(std::string* error = nullptr);
    void setText(std::string_view text);  // replaces everything (no undo)
    const std::filesystem::path& path() const { return path_; }
    std::string fileName() const;
    bool isCSharp() const { return csharp_; }
    std::filesystem::file_time_type diskTime() const { return diskTime_; }
    void setDiskTime(std::filesystem::file_time_type time) { diskTime_ = time; }

    // ---- text
    int lineCount() const { return static_cast<int>(lines_.size()); }
    const std::string& line(int i) const { return lines_[static_cast<size_t>(i)]; }
    std::string text() const;
    std::string textIn(TextRange range) const;
    TextPos clamp(TextPos p) const;
    TextPos endPos() const { return {lineCount() - 1, static_cast<int>(lines_.back().size())}; }
    // Next / previous character boundary (UTF-8 aware, crosses lines).
    TextPos next(TextPos p) const;
    TextPos prev(TextPos p) const;
    char32_t charAt(TextPos p) const;  // 0 at the end of a line

    // ---- editing (recorded for undo and for the language server)
    // Groups every edit until endEdit() into one undo step; nested calls are fine.
    void beginEdit(const Selection& before);
    void endEdit(const Selection& after);
    TextPos insert(TextPos at, std::string_view text);  // returns the end of the inserted text
    void erase(TextRange range);
    TextPos replace(TextRange range, std::string_view text);
    bool canUndo() const { return undoIndex_ > 0; }
    bool canRedo() const { return undoIndex_ < static_cast<int>(undo_.size()); }
    size_t undoCount() const { return static_cast<size_t>(undoIndex_); }
    size_t redoCount() const { return undo_.size() - static_cast<size_t>(undoIndex_); }
    // Was a step typing (letters in a row) or another edit (paste, delete line, ...)? i = 0: the next to undo / redo.
    bool undoIsTyping(size_t i) const { return undo_[static_cast<size_t>(undoIndex_) - 1 - i].typing; }
    bool redoIsTyping(size_t i) const { return undo_[static_cast<size_t>(undoIndex_) + i].typing; }
    bool undo(Selection& selection);
    bool redo(Selection& selection);
    // Typing several characters in a row is one undo step: the next edit joins the previous one
    // if it continues it within a short time.
    void allowMerge(bool allow) { mergeAllowed_ = allow; }

    int version() const { return version_; }
    bool dirty() const { return undoIndex_ != savedIndex_ || dirtyWithoutUndo_; }
    std::vector<Change> takeChanges();

    // ---- colors
    const std::vector<Token>& lexicalTokens(int line);
    // Semantic tokens of the whole document, for `version`; dropped for lines edited since.
    void setSemanticTokens(int version, std::vector<std::vector<Token>> perLine);
    const std::vector<Token>& semanticTokens(int line) const;

    // ---- diagnostics (moved along with edits until the server sends new ones)
    std::vector<Diagnostic> diagnostics;

private:
    struct Edit {
        TextPos start;
        std::string removed;
        std::string inserted;
    };
    struct UndoStep {
        std::vector<Edit> edits;
        Selection before, after;
        double time = 0;
        bool typing = false;
    };

    TextPos rawInsert(TextPos at, std::string_view text);
    std::string rawErase(TextRange range);
    void linesChanged(int firstLine, int oldLastLine, int newLastLine);
    void shiftMarkers(TextPos at, TextPos oldEnd, TextPos newEnd);
    void retokenizeFrom(int line);

    std::filesystem::path path_;
    std::vector<std::string> lines_{std::string()};
    bool crlf_ = false;
    bool bom_ = false;
    bool csharp_ = true;
    std::filesystem::file_time_type diskTime_{};

    std::vector<UndoStep> undo_;
    int undoIndex_ = 0;
    int savedIndex_ = 0;
    bool dirtyWithoutUndo_ = false;
    int editDepth_ = 0;
    UndoStep current_;
    bool mergeAllowed_ = false;
    int version_ = 1;
    std::vector<Change> changes_;

    // lexer state per line start, tokens per line (lazily recomputed from `dirtyFrom_`)
    std::vector<uint8_t> lineState_;
    std::vector<std::vector<Token>> lexical_;
    int dirtyFrom_ = 0;
    std::vector<std::vector<Token>> semantic_;
};

}  // namespace me::editor

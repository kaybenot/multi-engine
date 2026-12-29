#pragma once
// The editor's built-in code editor (Window > General > Code Editor, Ctrl+2).
//
// A light editor for C# scripts (and other text files of the project) with the help of the
// engine's C# language server (bin/tools/Engine.Tools.dll lsp), which it starts in the
// background when a project opens:
//   completion (Ctrl+Space), hover with documentation, parameter hints, live errors and the
//   engine's analyzer rules, quick fixes (Ctrl+.), go to definition (F12, also into the engine's
//   sources), find usages (Shift+F12), rename (F2), format (Ctrl+Shift+F), documentation (F1),
//   find / replace (Ctrl+F / Ctrl+H), go to line (Ctrl+G) and the usual editing keys.
// It is not meant to replace VS Code: "Open in external editor" is always one click away.
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include "CodeDocument.h"
#include "LspClient.h"
#include "me/editor/Undo.h"

namespace me::editor {

class CodeEditor {
public:
    using Json = nlohmann::json;

    // What the code editor needs from the rest of the editor.
    struct Host {
        std::function<void()> showWindow;                                   // open + focus the window
        std::function<void(const std::filesystem::path&, int line)> openExternal;  // the configured external editor
        std::function<void()> filesSaved;                                   // a script was saved (rebuild)
    };

    CodeEditor();
    ~CodeEditor();

    void setHost(Host host) { host_ = std::move(host); }

    // The project's C# language server starts right away, so it is ready when a file is opened.
    void openProject(const std::filesystem::path& projectRoot, const std::filesystem::path& engineDir, const std::string& language);
    void closeProject();  // documents are closed without asking (ask first: runOrAskToSave)
    void setLanguage(const std::string& code);

    // Opens (or shows) a file; line / column are 1-based (0 = keep the position).
    bool open(const std::filesystem::path& file, int line = 0, int column = 0);
    bool isOpen(const std::filesystem::path& file) const;

    void update(float dt);  // every frame, even when the window is closed
    void draw(bool* open);  // the window
    void onFilesChanged();  // files may have changed on disk (focus regained, git, build)

    // The editor has the keyboard: the editor's own shortcuts (Ctrl+S, F2, ...) stay away. Ctrl+Z / Ctrl+Y are the
    // undo service's: they reach the document in front through the window's undo stack.
    bool wantsShortcuts() const { return focused_; }

    bool hasUnsaved() const;
    bool saveAll();
    // For the recovery copies (DocumentRecovery.h): the unsaved files, what one says now, and putting that back as an unsaved step.
    std::vector<std::filesystem::path> unsavedFiles() const;
    std::string textOf(const std::filesystem::path& file) const;
    bool restoreText(const std::filesystem::path& file, const std::string& text);
    // Unsaved scripts? Ask (Save all / Don't save / Cancel), then run `action`.
    void runOrAskToSave(std::function<void()> action);
    void drawModals();  // the "unsaved scripts" question (call inside the frame)

    // Per-user preferences (font size, server on/off), stored with the editor settings.
    Json settings() const;
    void applySettings(const Json& settings);
    bool serverEnabled() const { return serverEnabled_; }
    void setServerEnabled(bool enabled);
    std::string serverStatus() const;

    // A request to the C# language server for the rest of the editor (the AI tools csharp_check,
    // csharp_outline, csharp_find). `done` runs on the main thread, from update(). Returns false
    // with the reason (in English, for an AI) when the server is not running.
    bool serverRequest(const std::string& method, Json params, std::function<void(const Json& result, const Json* error)> done,
                       std::string* whyNot = nullptr);

private:
    struct View {
        TextPos cursor, anchor;
        float preferredX = -1;  // column to keep when moving up / down
        float scrollX = 0, scrollY = 0;
        bool scrollToCursor = false;
        bool centerCursor = false;
    };
    struct OpenDoc {
        std::unique_ptr<CodeDocument> doc;
        View view;
        bool sentOpen = false;       // didOpen sent to the server
        int sentVersion = 0;
        int semanticVersion = -1;    // version the colors were asked for
        double semanticDue = 0;      // when to ask again
        int semanticRequest = 0;
        bool changedOnDisk = false;  // and modified here: ask
        std::vector<TextRange> highlights;  // occurrences of the name under the caret
        int highlightVersion = -1;
        TextPos highlightAt{-1, -1};
        double cursorMovedAt = 0;
        int widthVersion = -1;              // longest line, for the horizontal scrollbar
        int maxColumns = 0;
        int findVersion = -1;               // find matches, cached
        std::string findKey;
        std::vector<TextRange> findMatches;
    };
    struct CompletionItem {
        std::string label, detail, filter, sort, insert;
        int kind = 0;
        Json raw;
        bool snippet = false;
        bool complex = false;
        TextRange range;
        int score = 0;
    };

    OpenDoc* active();
    OpenDoc* find(const std::filesystem::path& file);
    int findIndex(const std::filesystem::path& file) const;
    void closeDoc(int index);
    bool saveDoc(OpenDoc& d);

    // ---- language server
    void startServer();
    void stopServer();
    void syncDocuments();
    void sendOpen(OpenDoc& d);
    void onNotification(const std::string& method, const Json& params);
    void requestSemanticTokens(OpenDoc& d);
    void watchFiles(bool initial);
    Json textDocument(const OpenDoc& d) const;
    Json position(const TextPos& p) const;
    static TextPos toPos(const Json& position);
    static TextRange toRange(const Json& range);
    void applyWorkspaceEdit(const Json& edit, const std::string& label);
    void applyTextEdits(OpenDoc& d, const Json& edits, bool moveCursor);
    void gotoLocation(const Json& location);

    // ---- features
    void triggerCompletion(bool invoked, const std::string& triggerChar = {});
    void filterCompletion();
    void acceptCompletion();
    void closeCompletion();
    void requestSignatureHelp(const std::string& triggerChar = {});
    void requestHover(TextPos at, ImVec2 screen);
    void requestDefinition(TextPos at);
    void requestReferences();
    void requestDocUrl();
    void requestCodeActions();
    void requestFormat();
    void beginRename();
    void requestHighlights(OpenDoc& d);
    void gotoProblem(int direction);

    // ---- editing
    CodeDocument::Selection selection(const OpenDoc& d) const { return {d.view.cursor, d.view.anchor}; }
    void setCursor(OpenDoc& d, TextPos p, bool select);
    void typeText(OpenDoc& d, const std::string& text);
    void insertNewline(OpenDoc& d);
    void deleteSelection(OpenDoc& d);
    void backspace(OpenDoc& d, bool word);
    void deleteForward(OpenDoc& d, bool word);
    void indentLines(OpenDoc& d, bool outdent);
    void toggleComment(OpenDoc& d);
    void moveLines(OpenDoc& d, int direction);
    void duplicate(OpenDoc& d);
    void deleteLines(OpenDoc& d);
    void copy(OpenDoc& d, bool cut);
    void paste(OpenDoc& d);
    void undo(OpenDoc& d, bool redo);
    TextPos wordStart(const CodeDocument& doc, TextPos p) const;
    TextPos wordEnd(const CodeDocument& doc, TextPos p) const;
    TextRange wordAt(const CodeDocument& doc, TextPos p) const;
    std::string indentOf(const std::string& line) const;
    std::optional<TextPos> matchingBracket(CodeDocument& doc, TextPos p) const;

    // ---- find
    void findNext(bool backwards, bool fromSelection = true);
    void replaceOne();
    void replaceAll();
    std::vector<TextRange> findAll(const CodeDocument& doc) const;

    // ---- drawing
    void drawTabs();
    void drawToolbar();
    void drawFindBar();
    void drawText(OpenDoc& d);
    void handleKeyboard(OpenDoc& d);
    void handleMouse(OpenDoc& d, ImVec2 origin, float textX);
    void drawCompletion(OpenDoc& d, ImVec2 caretScreen);
    void drawHover();
    void drawSignatureHelp(ImVec2 caretScreen);
    void drawCodeActions();
    void drawRename();
    void drawGotoLine();
    void drawReferences();
    void drawStatusBar(OpenDoc* d);
    void renderMarkdown(const std::string& markdown, float wrapWidth);
    void richText(const std::string& text, float wrapWidth, ImU32 color);
    void drawCodeLine(ImDrawList* draw, ImVec2 pos, const std::string& line, const std::vector<Token>& tokens);
    TextPos hitTest(const OpenDoc& d, ImVec2 mouse) const;
    int visualColumns(const std::string& line) const;
    float columnToX(const std::string& line, int column) const;
    int xToColumn(const std::string& line, float x) const;
    ImU32 colorOf(TokenKind kind) const;

    Host host_;
    std::filesystem::path projectRoot_;
    std::filesystem::path engineDir_;
    std::string language_ = "en";
    std::vector<OpenDoc> docs_;
    int active_ = -1;
    // Undo of the document in front (each document keeps its own steps).
    class DocumentUndo final : public UndoStack {
    public:
        explicit DocumentUndo(CodeEditor& editor) : UndoStack(""), editor_(editor) {}
        size_t undoCount() const override;
        size_t redoCount() const override;
        std::string undoName(size_t i = 0) const override;
        std::string redoName(size_t i = 0) const override;
        bool undo() override;
        bool redo() override;
        std::string fingerprint() const override;

    private:
        CodeEditor& editor_;
    };
    std::unique_ptr<DocumentUndo> undoStack_ = std::make_unique<DocumentUndo>(*this);
    int requestedTab_ = -1;
    bool focused_ = false;
    bool focusText_ = false;
    int focusWindowFrames_ = 0;
    ImGuiID textId_ = 0;
    double time_ = 0;

    // look
    float fontSize_ = 16.0f;
    int tabSize_ = 4;
    float charWidth_ = 8;
    float lineHeight_ = 18;
    ImFont* font_ = nullptr;

    // server
    std::unique_ptr<LspClient> lsp_;
    bool serverEnabled_ = true;
    std::string serverState_ = "off";
    std::string serverMessage_;
    double restartAt_ = 0;
    int restarts_ = 0;  // since the server last loaded the project
    // This many failed starts in a row are shown as an error (with the server's own message), not as a restart.
    static constexpr int kRestartsBeforeError = 3;
    std::vector<std::string> semanticLegend_;
    std::unordered_map<std::string, std::filesystem::file_time_type> watched_;
    double watchTimer_ = 0;

    // completion
    bool completionOpen_ = false;
    int completionRequest_ = 0;
    std::vector<CompletionItem> completionItems_;
    std::vector<int> completionShown_;
    int completionSelected_ = 0;
    TextPos completionStart_;
    bool completionScroll_ = false;
    Json completionDoc_;  // resolved documentation of the selected item
    int completionDocFor_ = -1;
    int completionResolve_ = 0;
    int pendingCommit_ = 0;

    // hover
    struct Hover {
        bool visible = false;
        std::string markdown;
        std::vector<Diagnostic> diagnosticCopies;
        ImVec2 screen;
        TextRange range;
        TextPos requestedAt{-1, -1};
        int request = 0;
        double since = 0;
        bool windowHovered = false;
    } hover_;
    TextPos mouseTextPos_{-1, -1};
    double mouseRestSince_ = 0;
    ImVec2 lastMouse_;

    // signature help
    bool signatureOpen_ = false;
    Json signature_;
    int signatureRequest_ = 0;

    // code actions
    bool actionsOpen_ = false;
    Json actions_;
    ImVec2 actionsAt_;

    // rename / go to line / find
    bool renameOpen_ = false;
    char renameBuffer_[128] = {};
    TextPos renameAt_;
    bool gotoOpen_ = false;
    char gotoBuffer_[16] = {};
    bool findOpen_ = false;
    bool replaceOpen_ = false;
    bool findFocus_ = false;
    char findBuffer_[256] = {};
    char replaceBuffer_[256] = {};
    bool findCase_ = false;
    bool findWord_ = false;

    // references
    struct Reference {
        std::filesystem::path file;
        TextRange range;
        std::string preview;
    };
    std::vector<Reference> references_;
    bool referencesOpen_ = false;
    std::string referencesTitle_;

    // mouse selection
    bool mouseSelecting_ = false;
    int clickCount_ = 0;
    double lastClickTime_ = 0;
    TextPos lastClickPos_;
    TextRange clickWord_;

    // unsaved question
    bool askSave_ = false;
    std::function<void()> afterSave_;

    // layout of the text area this frame (for hit tests and popups)
    ImVec2 textOrigin_;   // screen position of line 0, column 0
    float textLeft_ = 0;  // where the gutter ends
    ImVec2 caretScreen_;
    ImGuiWindow* textWindow_ = nullptr;
    const CodeDocument* scrolledDoc_ = nullptr;  // whose scroll position the text area shows
    bool signatureDirty_ = false;
    int completionResolveFor_ = -1;
    double completionSelectedAt_ = 0;

    std::string status_;  // last message (saved, errors)
    double statusTime_ = 0;
};

}  // namespace me::editor

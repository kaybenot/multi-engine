// Code editor: the window, the text area, input and popups (see CodeEditor.h).
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

#include "CSharpLexer.h"
#include "CodeEditor.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"

namespace me::editor {
namespace fs = std::filesystem;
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

int utf8Length(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

void appendUtf8(std::string& out, unsigned int c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

ImFont* monoFont() {
    ImGuiIO& io = ImGui::GetIO();
    return io.Fonts->Fonts.Size > 1 ? io.Fonts->Fonts[1] : nullptr;
}

// Squiggly underline (errors, warnings) or dots (suggestions).
void squiggle(ImDrawList* draw, float x0, float x1, float y, ImU32 color, bool dotted) {
    if (dotted) {
        for (float x = x0; x < x1; x += 3.0f) draw->AddRectFilled(ImVec2(x, y), ImVec2(x + 1.5f, y + 1.5f), color);
        return;
    }
    ImVec2 points[512];
    int n = 0;
    const float step = 2.5f, amplitude = 1.5f;
    for (float x = x0; x <= x1 && n < 512; x += step, ++n) points[n] = ImVec2(x, y + ((n & 1) ? amplitude : -amplitude) + amplitude);
    if (n > 1) draw->AddPolyline(points, n, color, 1.0f);
}

const char* kindLetter(int kind, ImU32& color) {
    using ui::Hue;
    switch (kind) {
        case 2: case 3: case 4: color = ui::hueColor(Hue::Violet); return "M";   // method, function, constructor
        case 5: color = ui::hueColor(Hue::Sky); return "F";                      // field
        case 6: color = ui::hueColor(Hue::Sky); return "V";                      // variable
        case 7: color = ui::hueColor(Hue::Amber); return "C";                    // class
        case 8: color = ui::hueColor(Hue::Teal); return "I";                     // interface
        case 9: color = ui::hueColor(Hue::Gray); return "N";                     // module / namespace
        case 10: color = ui::hueColor(Hue::Sky); return "P";                     // property
        case 13: color = ui::hueColor(Hue::Amber); return "E";                   // enum
        case 14: color = ui::hueColor(Hue::Indigo); return "K";                  // keyword
        case 15: color = ui::color(ui::Role::Text); return "S";                  // snippet
        case 20: color = ui::hueColor(Hue::Sky); return "e";                     // enum member
        case 21: color = ui::hueColor(Hue::Sky); return "c";                     // constant
        case 22: color = ui::hueColor(Hue::Teal); return "S";                    // struct
        case 23: color = ui::hueColor(Hue::Amber); return "e";                   // event
        case 25: color = ui::hueColor(Hue::Teal); return "T";                    // type parameter
        default: color = ui::hueColor(Hue::Gray); return "·";
    }
}

}  // namespace

// ============================================================================ geometry

int CodeEditor::visualColumns(const std::string& line) const {
    int col = 0;
    for (size_t i = 0; i < line.size();) {
        if (line[i] == '\t') col = (col / tabSize_ + 1) * tabSize_;
        else ++col;
        i += static_cast<size_t>(utf8Length(static_cast<unsigned char>(line[i])));
    }
    return col;
}

float CodeEditor::columnToX(const std::string& line, int column) const {
    int col = 0;
    for (size_t i = 0; i < line.size() && static_cast<int>(i) < column;) {
        if (line[i] == '\t') col = (col / tabSize_ + 1) * tabSize_;
        else ++col;
        i += static_cast<size_t>(utf8Length(static_cast<unsigned char>(line[i])));
    }
    return static_cast<float>(col) * charWidth_;
}

int CodeEditor::xToColumn(const std::string& line, float x) const {
    int col = 0;
    size_t i = 0;
    while (i < line.size()) {
        int next = line[i] == '\t' ? (col / tabSize_ + 1) * tabSize_ : col + 1;
        float mid = (static_cast<float>(col) + static_cast<float>(next - col) * 0.5f) * charWidth_;
        if (x < mid) break;
        col = next;
        i += static_cast<size_t>(utf8Length(static_cast<unsigned char>(line[i])));
    }
    return static_cast<int>(std::min(i, line.size()));
}

TextPos CodeEditor::hitTest(const OpenDoc& d, ImVec2 mouse) const {
    int line = static_cast<int>(std::floor((mouse.y - textOrigin_.y) / lineHeight_));
    line = std::clamp(line, 0, d.doc->lineCount() - 1);
    return {line, xToColumn(d.doc->line(line), mouse.x - textOrigin_.x)};
}

ImU32 CodeEditor::colorOf(TokenKind kind) const {
    using ui::Syntax;
    switch (kind) {
        case TokenKind::Keyword: return ui::syntaxColor(Syntax::Keyword);
        case TokenKind::ControlKeyword: return ui::syntaxColor(Syntax::ControlKeyword);
        case TokenKind::Comment: return ui::syntaxColor(Syntax::Comment);
        case TokenKind::XmlDoc: return ui::syntaxColor(Syntax::DocComment);
        case TokenKind::String: return ui::syntaxColor(Syntax::String);
        case TokenKind::StringEscape: return ui::syntaxColor(Syntax::StringEscape);
        case TokenKind::Number: return ui::syntaxColor(Syntax::Number);
        case TokenKind::Preprocessor: return ui::syntaxColor(Syntax::Preprocessor);
        case TokenKind::Excluded: return ui::syntaxColor(Syntax::Excluded);
        case TokenKind::Class:
        case TokenKind::Struct:
        case TokenKind::Delegate: return ui::syntaxColor(Syntax::Type);
        case TokenKind::Interface:
        case TokenKind::TypeParameter:
        case TokenKind::Enum: return ui::syntaxColor(Syntax::Interface);
        case TokenKind::Method: return ui::syntaxColor(Syntax::Method);
        case TokenKind::Property:
        case TokenKind::Field:
        case TokenKind::Event:
        case TokenKind::Local:
        case TokenKind::Parameter: return ui::syntaxColor(Syntax::Variable);
        case TokenKind::Constant:
        case TokenKind::EnumMember: return ui::syntaxColor(Syntax::Constant);
        case TokenKind::Label: return ui::syntaxColor(Syntax::Label);
        default: return ui::syntaxColor(Syntax::Plain);
    }
}

// One line of code with its colors (lexical tokens, then semantic ones on top).
void CodeEditor::drawCodeLine(ImDrawList* draw, ImVec2 pos, const std::string& line, const std::vector<Token>& tokens) {
    if (line.empty()) return;
    std::vector<TokenKind> kinds(line.size(), TokenKind::Default);
    for (const Token& t : tokens)
        for (int c = std::max(0, t.start); c < std::min<int>(t.end, static_cast<int>(line.size())); ++c) kinds[static_cast<size_t>(c)] = t.kind;
    ImFont* font = ImGui::GetFont();
    const float size = ImGui::GetFontSize();
    // the current font's own width: hovers draw code smaller than the editor does
    const float cw = font->CalcTextSizeA(size, FLT_MAX, 0.0f, "M").x;
    int col = 0;
    size_t i = 0;
    while (i < line.size()) {
        if (line[i] == '\t') {
            col = (col / tabSize_ + 1) * tabSize_;
            ++i;
            continue;
        }
        if (line[i] == ' ') {
            ++col;
            ++i;
            continue;
        }
        // a run of one color without tabs / spaces
        size_t start = i;
        int startCol = col;
        TokenKind kind = kinds[i];
        while (i < line.size() && line[i] != '\t' && line[i] != ' ' && kinds[i] == kind) {
            i += static_cast<size_t>(utf8Length(static_cast<unsigned char>(line[i])));
            ++col;
        }
        i = std::min(i, line.size());
        draw->AddText(font, size, ImVec2(pos.x + static_cast<float>(startCol) * cw, pos.y), colorOf(kind), line.data() + start, line.data() + i);
    }
}

// ============================================================================ window

void CodeEditor::draw(bool* open) {
    const std::string title = windowTitle("Code Editor", "CodeEditor");
    // a file was opened: bring the editor to the front (a couple of frames later, so it also
    // works right after start, when the dock layout is still being restored)
    if (focusWindowFrames_ > 0 && --focusWindowFrames_ == 0) {
        ImGui::SetNextWindowFocus();
        focusText_ = true;  // focusing the window takes the keyboard from the text: give it back
    }
    if (!ImGui::FindWindowByName(title.c_str()))
        if (ImGuiWindow* scene = ImGui::FindWindowByName("###Viewport"); scene && scene->DockId)
            ImGui::SetNextWindowDockID(scene->DockId, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(900, 640), ImGuiCond_FirstUseEver);
    const bool visible = ImGui::Begin(title.c_str(), open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (!visible) {
        focused_ = false;
        ImGui::End();
        return;
    }
    undoService().bind(*undoStack_);  // Ctrl+Z / Ctrl+Y: the document in front
    font_ = monoFont();

    drawTabs();
    OpenDoc* d = active();
    if (!d) {
        focused_ = false;
        ImVec2 avail = ImGui::GetContentRegionAvail();
        const char* hint = tr("Open a script: double-click a .cs file in the Project panel, or create one there (Create > C# ...).");
        ImVec2 size = ImGui::CalcTextSize(hint, nullptr, false, avail.x * 0.8f);
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + (avail.x - size.x) * 0.5f, ImGui::GetCursorPosY() + avail.y * 0.4f));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + avail.x * 0.8f);
        ImGui::TextDisabled("%s", hint);
        ImGui::PopTextWrapPos();
        drawStatusBar(nullptr);
        ImGui::End();
        return;
    }
    drawToolbar();
    if (d->changedOnDisk) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::color(ui::Role::Warn, 0.3f));
        ImGui::BeginChild("##ondisk", ImVec2(0, ImGui::GetFrameHeightWithSpacing() + 4), ImGuiChildFlags_None);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tr("The file changed on disk and here."));
        ImGui::SameLine();
        if (ui::smallButton(tr("Load from disk"))) {
            d->doc->load(d->doc->path());
            d->view.cursor = d->doc->clamp(d->view.cursor);
            d->view.anchor = d->view.cursor;
            d->sentOpen = false;
            d->changedOnDisk = false;
        }
        ImGui::SameLine();
        if (ui::smallButton(tr("Keep my version"))) {
            d->changedOnDisk = false;
            std::error_code ec;
            d->doc->setDiskTime(fs::last_write_time(d->doc->path(), ec));
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    if (findOpen_) drawFindBar();

    const float statusHeight = ImGui::GetFrameHeight();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    const float referencesHeight = referencesOpen_ ? std::max(110.0f, avail.y * 0.28f) : 0.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::color(ui::Role::Paper));
    ImGuiWindowFlags flags = ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoNavFocus;
    if (ImGui::GetIO().KeyCtrl) flags |= ImGuiWindowFlags_NoScrollWithMouse;  // Ctrl+wheel zooms
    ImGui::BeginChild("##text", ImVec2(0, std::max(50.0f, avail.y - statusHeight - referencesHeight)), ImGuiChildFlags_None, flags);
    drawText(*d);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();

    if (referencesOpen_) drawReferences();
    drawStatusBar(active());

    // popups (after the text, so they are on top)
    if (OpenDoc* doc = active()) {
        if (completionOpen_) drawCompletion(*doc, caretScreen_);
        if (signatureOpen_ && !completionOpen_) drawSignatureHelp(caretScreen_);
    }
    drawHover();
    drawCodeActions();
    drawRename();
    drawGotoLine();
    ImGui::End();
}

void CodeEditor::drawTabs() {
    if (!ImGui::BeginTabBar("##documents", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_TabListPopupButton)) return;
    int close = -1;
    for (int i = 0; i < static_cast<int>(docs_.size()); ++i) {
        OpenDoc& d = docs_[static_cast<size_t>(i)];
        bool keep = true;
        ImGuiTabItemFlags flags = d.doc->dirty() ? ImGuiTabItemFlags_UnsavedDocument : 0;
        if (requestedTab_ == i) flags |= ImGuiTabItemFlags_SetSelected;
        std::string label = d.doc->fileName() + "###doc" + pathToUtf8(d.doc->path());
        if (ImGui::BeginTabItem(label.c_str(), &keep, flags)) {
            if (active_ != i && requestedTab_ < 0) {
                active_ = i;
                closeCompletion();
                hover_.visible = false;
                signatureOpen_ = false;
            }
            ImGui::EndTabItem();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", pathToUtf8(d.doc->path()).c_str());
        if (ImGui::IsItemClicked(ImGuiMouseButton_Middle)) keep = false;
        if (!keep) close = i;
    }
    requestedTab_ = -1;
    ImGui::EndTabBar();
    if (close >= 0) {
        OpenDoc& d = docs_[static_cast<size_t>(close)];
        if (d.doc->dirty()) {
            // ask about this one file
            active_ = close;
            requestedTab_ = close;
            fs::path file = d.doc->path();
            afterSave_ = [this, file] {
                int i = findIndex(file);
                if (i >= 0) closeDoc(i);
            };
            askSave_ = true;
        } else {
            closeDoc(close);
        }
    }
}

void CodeEditor::drawToolbar() {
    OpenDoc* d = active();
    if (!d) return;
    std::string where = pathToUtf8(d->doc->path());
    if (!projectRoot_.empty()) {
        std::error_code ec;
        fs::path rel = fs::relative(d->doc->path(), projectRoot_, ec);
        if (!ec && !rel.empty() && rel.native()[0] != '.') where = pathToUtf8(rel);
    }
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", where.c_str());

    const char* ext = tr("Open in external editor");
    const char* docs = tr("Documentation (F1)");
    const char* format = tr("Format");
    float width = ImGui::CalcTextSize(ext).x + ImGui::CalcTextSize(docs).x + ImGui::CalcTextSize(format).x + ImGui::GetStyle().FramePadding.x * 6 +
                  ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 20, right - width));
    ImGui::BeginDisabled(!d->doc->isCSharp() || !lsp_ || !lsp_->ready());
    if (ui::smallButton(format)) requestFormat();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Ctrl+Shift+F");
    ImGui::SameLine();
    if (ui::smallButton(docs)) requestDocUrl();
    ImGui::SameLine();
    if (ui::smallButton(ext) && host_.openExternal) {
        if (d->doc->dirty()) saveDoc(*d);
        host_.openExternal(d->doc->path(), d->view.cursor.line + 1);
    }
}

void CodeEditor::drawFindBar() {
    OpenDoc* d = active();
    if (!d) return;
    ImGui::PushID("find");
    ImGui::SetNextItemWidth(260);
    if (findFocus_) {
        ImGui::SetKeyboardFocusHere();
        findFocus_ = false;
    }
    const bool enter = ImGui::InputTextWithHint("##find", tr("Find"), findBuffer_, sizeof(findBuffer_), ImGuiInputTextFlags_EnterReturnsTrue);
    const bool findFocused = ImGui::IsItemActive();
    if (enter) {
        findNext(ImGui::GetIO().KeyShift);
        findFocus_ = true;
    }
    ImGui::SameLine();
    // matches
    std::string key = std::string(findBuffer_) + (findCase_ ? "1" : "0") + (findWord_ ? "1" : "0");
    if (d->findVersion != d->doc->version() || d->findKey != key) {
        d->findMatches = findAll(*d->doc);
        d->findVersion = d->doc->version();
        d->findKey = key;
    }
    int current = 0;
    TextRange sel{std::min(d->view.cursor, d->view.anchor), std::max(d->view.cursor, d->view.anchor)};
    for (size_t i = 0; i < d->findMatches.size(); ++i)
        if (d->findMatches[i].start == sel.start && d->findMatches[i].end == sel.end) current = static_cast<int>(i) + 1;
    if (findBuffer_[0]) ImGui::TextDisabled("%d/%d", current, static_cast<int>(d->findMatches.size()));
    else ImGui::TextDisabled("    ");
    ImGui::SameLine();
    if (ui::smallButton("^")) findNext(true);
    ImGui::SameLine();
    if (ui::smallButton("v")) findNext(false);
    ImGui::SameLine();
    ImGui::Checkbox("Aa", &findCase_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Match case"));
    ImGui::SameLine();
    ImGui::Checkbox(tr("Word"), &findWord_);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Replace"), &replaceOpen_);
    ImGui::SameLine();
    if (ui::smallButton("x")) {
        findOpen_ = false;
        focusText_ = true;
    }
    if (replaceOpen_) {
        ImGui::SetNextItemWidth(260);
        if (ImGui::InputTextWithHint("##replace", tr("Replace with"), replaceBuffer_, sizeof(replaceBuffer_), ImGuiInputTextFlags_EnterReturnsTrue))
            replaceOne();
        ImGui::SameLine();
        if (ui::smallButton(tr("Replace"))) replaceOne();
        ImGui::SameLine();
        if (ui::smallButton(tr("Replace all"))) replaceAll();
    }
    // keys while typing in the find field
    if (findFocused || ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            findOpen_ = false;
            focusText_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_F3)) findNext(ImGui::GetIO().KeyShift);
    }
    ImGui::PopID();
}

void CodeEditor::drawStatusBar(OpenDoc* d) {
    ImGui::Separator();
    const float rightEdge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    if (d) {
        // column in characters (1-based)
        const std::string& line = d->doc->line(d->view.cursor.line);
        int chars = 1;
        for (int i = 0; i < d->view.cursor.column && i < static_cast<int>(line.size()); i += utf8Length(static_cast<unsigned char>(line[static_cast<size_t>(i)]))) ++chars;
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s", trf("Ln {}, Col {}", d->view.cursor.line + 1, chars).c_str());
        int errors = 0, warnings = 0, infos = 0;
        for (const Diagnostic& diag : d->doc->diagnostics) (diag.severity == 1 ? errors : diag.severity == 2 ? warnings : infos)++;
        ImGui::SameLine(0, 24);
        ImGui::PushStyleColor(ImGuiCol_Text, errors ? ui::color(ui::Role::Bad) : ui::color(ui::Role::TextDim));
        ImGui::Text("%s", trf("{} errors", errors).c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemClicked()) gotoProblem(1);
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, warnings ? ui::color(ui::Role::Warn) : ui::color(ui::Role::TextDim));
        ImGui::Text("%s", trf("{} warnings", warnings).c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemClicked()) gotoProblem(1);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("F8: next problem, Shift+F8: previous"));
    }
    // server
    ImGui::SameLine(0, 24);
    ImU32 dot = serverState_ == "ready" ? ui::color(ui::Role::Good)
                : (serverState_ == "loading" || serverState_ == "starting" || serverState_ == "restarting") ? ui::color(ui::Role::Warn)
                : serverState_ == "warning" ? ui::color(ui::Role::Warn)
                : ui::color(ui::Role::TextDim);
    if (serverState_ == "error" || serverState_ == "failed" || serverState_ == "missing") dot = ui::color(ui::Role::Bad);
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + 5, p.y + h * 0.5f), 4.0f, dot);
    ImGui::Dummy(ImVec2(12, h));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(serverStatus().c_str());
    if (ImGui::IsItemHovered() && !serverMessage_.empty()) ImGui::SetTooltip("%s", serverMessage_.c_str());
    if (!status_.empty() && time_ - statusTime_ < 6.0) {
        ImGui::SameLine(0, 24);
        ImGui::TextDisabled("%s", status_.c_str());
    }
    if (d) {
        std::string right = std::string("UTF-8  ") + trf("Spaces: {}", tabSize_) + "  " + std::to_string(static_cast<int>(fontSize_)) + "px";
        float w = ImGui::CalcTextSize(right.c_str()).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10, rightEdge - w));
        ImGui::TextDisabled("%s", right.c_str());
    }
}

void CodeEditor::drawReferences() {
    ImGui::Separator();
    ImGui::BeginChild("##references", ImVec2(0, std::max(110.0f, ImGui::GetContentRegionAvail().y * 0.28f)), ImGuiChildFlags_None);
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::TextUnformatted(referencesTitle_.c_str());
    ImGui::SameLine(right - ImGui::GetFrameHeight());
    if (ui::smallButton("x")) referencesOpen_ = false;
    fs::path lastFile;
    for (size_t i = 0; i < references_.size(); ++i) {
        const Reference& r = references_[i];
        if (r.file != lastFile) {
            std::error_code ec;
            fs::path rel = projectRoot_.empty() ? r.file : fs::relative(r.file, projectRoot_, ec);
            ImGui::TextDisabled("%s", pathToUtf8(ec || rel.empty() ? r.file : rel).c_str());
            lastFile = r.file;
        }
        ImGui::PushID(static_cast<int>(i));
        std::string preview = r.preview;
        size_t first = preview.find_first_not_of(" \t");
        if (first != std::string::npos) preview.erase(0, first);
        std::string label = "  " + std::to_string(r.range.start.line + 1) + ":  " + preview;
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick)) {
            Json loc = {{"uri", pathToUri(r.file)}, {"range", {{"start", {{"line", r.range.start.line}, {"character", r.range.start.column}}}, {"end", {{"line", r.range.end.line}, {"character", r.range.end.column}}}}}};
            gotoLocation(loc);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
}

// ============================================================================ text area

void CodeEditor::drawText(OpenDoc& d) {
    ImGuiContext& g = *GImGui;
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    textWindow_ = window;
    textId_ = window->GetID("##code");
    CodeDocument& doc = *d.doc;

    ImGui::PushFont(font_, fontSize_);
    charWidth_ = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.0f, "M").x;
    lineHeight_ = std::floor(ImGui::GetFontSize() * 1.4f);
    int lines = doc.lineCount();
    int digits = 1;
    for (int n = lines; n >= 10; n /= 10) ++digits;
    const float gutter = (static_cast<float>(std::max(3, digits)) + 3.0f) * charWidth_;
    const ImRect inner = window->InnerRect;
    textLeft_ = inner.Min.x + gutter;
    textOrigin_ = ImVec2(window->Pos.x - window->Scroll.x + gutter + charWidth_ * 0.5f, window->Pos.y - window->Scroll.y + 4.0f);

    // ---- focus: the text area behaves like one big text field
    const bool hoveredWindow = ImGui::IsWindowHovered();
    if (focusText_ || (hoveredWindow && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) || (hoveredWindow && ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        ImGui::SetActiveID(textId_, window);
        ImGui::SetFocusID(textId_, window);
        ImGui::FocusWindow(window);
        focusText_ = false;
    }
    if (g.ActiveId == textId_ && g.NavWindow != window) ImGui::ClearActiveID();
    focused_ = g.ActiveId == textId_;
    if (focused_) {
        ImGui::KeepAliveID(textId_);
        ImGui::SetActiveIdUsingAllKeyboardKeys();
        g.ActiveIdAllowOverlap = true;
        handleKeyboard(d);
    }
    handleMouse(d, textOrigin_, textLeft_);
    if (!active() || active()->doc.get() != &doc) {  // the document changed (go to definition, closed)
        ImGui::PopFont();
        return;
    }
    lines = doc.lineCount();  // typing may have added or removed lines

    // ---- each document keeps its own scroll position (the text area is shared)
    if (scrolledDoc_ != &doc) {
        ImGui::SetScrollY(d.view.scrollY);
        ImGui::SetScrollX(d.view.scrollX);
        scrolledDoc_ = &doc;
    } else {
        d.view.scrollY = window->Scroll.y;
        d.view.scrollX = window->Scroll.x;
    }

    // ---- scrolling to the caret
    const float viewHeight = inner.GetHeight();
    const float viewWidth = inner.GetWidth() - gutter;
    const float caretY = static_cast<float>(d.view.cursor.line) * lineHeight_;
    if (d.view.centerCursor) {
        ImGui::SetScrollY(std::max(0.0f, caretY - viewHeight * 0.4f));
        d.view.centerCursor = false;
        d.view.scrollToCursor = false;
    } else if (d.view.scrollToCursor) {
        if (caretY < window->Scroll.y) ImGui::SetScrollY(caretY);
        else if (caretY + lineHeight_ * 2 > window->Scroll.y + viewHeight) ImGui::SetScrollY(caretY + lineHeight_ * 2 - viewHeight);
        const float caretX = columnToX(doc.line(d.view.cursor.line), d.view.cursor.column);
        if (caretX < window->Scroll.x) ImGui::SetScrollX(std::max(0.0f, caretX - charWidth_ * 4));
        else if (caretX + charWidth_ * 4 > window->Scroll.x + viewWidth) ImGui::SetScrollX(caretX + charWidth_ * 4 - viewWidth);
        d.view.scrollToCursor = false;
    }

    // ---- what is visible
    const int first = std::clamp(static_cast<int>(window->Scroll.y / lineHeight_) - 1, 0, lines - 1);
    const int last = std::clamp(first + static_cast<int>(viewHeight / lineHeight_) + 2, first, lines - 1);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 selectionColor = focused_ ? ui::color(ui::Role::Accent, 0.4f) : ui::color(ui::Role::TextDim, 0.3f);
    const TextPos selA = std::min(d.view.cursor, d.view.anchor), selB = std::max(d.view.cursor, d.view.anchor);
    const float textOffsetY = (lineHeight_ - ImGui::GetFontSize()) * 0.5f;

    draw->PushClipRect(ImVec2(textLeft_, inner.Min.y), inner.Max, true);
    // current line
    if (selA == selB) {
        float y = textOrigin_.y + caretY;
        draw->AddRectFilled(ImVec2(textLeft_, y), ImVec2(inner.Max.x, y + lineHeight_), ui::color(ui::Role::Text, 0.04f));
    }
    // find matches
    if (findOpen_ && findBuffer_[0]) {
        if (d.findVersion != doc.version()) {
            d.findMatches = findAll(doc);
            d.findVersion = doc.version();
        }
        for (const TextRange& m : d.findMatches) {
            if (m.start.line < first || m.start.line > last) continue;
            const std::string& l = doc.line(m.start.line);
            float y = textOrigin_.y + static_cast<float>(m.start.line) * lineHeight_;
            draw->AddRectFilled(ImVec2(textOrigin_.x + columnToX(l, m.start.column), y), ImVec2(textOrigin_.x + columnToX(l, m.end.column), y + lineHeight_),
                                ui::color(ui::Role::Highlight, 0.35f));
        }
    }
    // occurrences of the name under the caret
    if (d.highlightVersion == doc.version())
        for (const TextRange& r : d.highlights) {
            if (r.start.line < first || r.start.line > last || r.start.line != r.end.line) continue;
            const std::string& l = doc.line(r.start.line);
            float y = textOrigin_.y + static_cast<float>(r.start.line) * lineHeight_;
            draw->AddRectFilled(ImVec2(textOrigin_.x + columnToX(l, r.start.column), y), ImVec2(textOrigin_.x + columnToX(l, r.end.column), y + lineHeight_),
                                ui::color(ui::Role::TextDim, 0.3f));
        }
    // selection
    if (selA != selB)
        for (int l = std::max(first, selA.line); l <= std::min(last, selB.line); ++l) {
            const std::string& line = doc.line(l);
            float x0 = l == selA.line ? columnToX(line, selA.column) : 0.0f;
            float x1 = l == selB.line ? columnToX(line, selB.column) : columnToX(line, static_cast<int>(line.size())) + charWidth_ * 0.6f;
            float y = textOrigin_.y + static_cast<float>(l) * lineHeight_;
            draw->AddRectFilled(ImVec2(textOrigin_.x + x0, y), ImVec2(textOrigin_.x + x1, y + lineHeight_), selectionColor);
        }
    // matching bracket
    if (selA == selB && doc.isCSharp())
        if (auto match = matchingBracket(doc, d.view.cursor)) {
            for (TextPos p : {*match, doc.charAt(d.view.cursor) && std::strchr("()[]{}", static_cast<char>(doc.charAt(d.view.cursor))) ? d.view.cursor : doc.prev(d.view.cursor)}) {
                if (p.line < first || p.line > last) continue;
                const std::string& l = doc.line(p.line);
                float x = textOrigin_.x + columnToX(l, p.column), y = textOrigin_.y + static_cast<float>(p.line) * lineHeight_;
                draw->AddRect(ImVec2(x, y + 1), ImVec2(x + charWidth_, y + lineHeight_ - 1), ui::color(ui::Role::TextDim, 0.78f));
            }
        }
    // text
    std::vector<Token> merged;
    for (int l = first; l <= last; ++l) {
        merged = doc.lexicalTokens(l);
        const auto& semantic = doc.semanticTokens(l);
        merged.insert(merged.end(), semantic.begin(), semantic.end());
        drawCodeLine(draw, ImVec2(textOrigin_.x, textOrigin_.y + static_cast<float>(l) * lineHeight_ + textOffsetY), doc.line(l), merged);
    }
    // diagnostics
    for (const Diagnostic& diag : doc.diagnostics) {
        if (diag.range.end.line < first || diag.range.start.line > last) continue;
        ImU32 color = diag.severity == 1 ? ui::color(ui::Role::Bad) : diag.severity == 2 ? ui::color(ui::Role::Warn) : ui::color(ui::Role::Info, 0.86f);
        for (int l = std::max(first, diag.range.start.line); l <= std::min(last, diag.range.end.line); ++l) {
            const std::string& line = doc.line(l);
            int c0 = l == diag.range.start.line ? diag.range.start.column : 0;
            int c1 = l == diag.range.end.line ? diag.range.end.column : static_cast<int>(line.size());
            float x0 = columnToX(line, c0), x1 = columnToX(line, c1);
            if (x1 - x0 < charWidth_) x1 = x0 + charWidth_;  // a zero-width problem (missing ';')
            float y = textOrigin_.y + static_cast<float>(l + 1) * lineHeight_ - 3.0f;
            squiggle(draw, textOrigin_.x + x0, textOrigin_.x + x1, y, color, diag.severity >= 3);
        }
    }
    // caret
    {
        const std::string& l = doc.line(d.view.cursor.line);
        caretScreen_ = ImVec2(textOrigin_.x + columnToX(l, d.view.cursor.column), textOrigin_.y + caretY);
        const bool blinkOn = std::fmod(time_ - d.cursorMovedAt, 1.0) < 0.6;
        if (focused_ && blinkOn)
            draw->AddRectFilled(caretScreen_, ImVec2(caretScreen_.x + 2.0f, caretScreen_.y + lineHeight_), ui::color(ui::Role::Text));
        if (focused_) {
            g.PlatformImeData.WantVisible = true;
            g.PlatformImeData.WantTextInput = true;
            g.PlatformImeData.InputPos = ImVec2(caretScreen_.x - 1.0f, caretScreen_.y);
            g.PlatformImeData.InputLineHeight = lineHeight_;
            g.PlatformImeData.ViewportId = window->Viewport->ID;
        }
    }
    draw->PopClipRect();

    // ---- gutter: line numbers and problem markers (does not scroll sideways)
    draw->AddRectFilled(ImVec2(inner.Min.x, inner.Min.y), ImVec2(textLeft_, inner.Max.y), ui::color(ui::Role::Paper));
    std::vector<int> worst(static_cast<size_t>(last - first + 1), 9);
    for (const Diagnostic& diag : doc.diagnostics)
        if (diag.range.start.line >= first && diag.range.start.line <= last)
            worst[static_cast<size_t>(diag.range.start.line - first)] = std::min(worst[static_cast<size_t>(diag.range.start.line - first)], diag.severity);
    char number[16];
    for (int l = first; l <= last; ++l) {
        std::snprintf(number, sizeof(number), "%d", l + 1);
        float w = ImGui::CalcTextSize(number).x;
        float y = textOrigin_.y + static_cast<float>(l) * lineHeight_;
        draw->AddText(ImVec2(textLeft_ - w - charWidth_ * 1.5f, y + textOffsetY), l == d.view.cursor.line ? ui::color(ui::Role::Text) : ui::color(ui::Role::TextDim), number);
        int sev = worst[static_cast<size_t>(l - first)];
        if (sev <= 3)
            draw->AddCircleFilled(ImVec2(inner.Min.x + charWidth_ * 0.6f, y + lineHeight_ * 0.5f), std::max(2.5f, charWidth_ * 0.28f),
                                  sev == 1 ? ui::color(ui::Role::Bad) : sev == 2 ? ui::color(ui::Role::Warn) : ui::color(ui::Role::Info, 0.78f));
    }

    // ---- content size (scrollbars): the longest line, and half a page past the end
    if (d.widthVersion != doc.version()) {
        d.maxColumns = 0;
        for (int l = 0; l < lines; ++l) d.maxColumns = std::max(d.maxColumns, visualColumns(doc.line(l)));
        d.widthVersion = doc.version();
    }
    ImGui::SetCursorPos(ImVec2(0, 0));
    ImGui::Dummy(ImVec2(gutter + static_cast<float>(d.maxColumns + 8) * charWidth_, static_cast<float>(lines) * lineHeight_ + viewHeight * 0.5f));

    // the name under the caret: its other uses, after a short rest
    if (d.highlightAt != d.view.cursor && time_ - d.cursorMovedAt > 0.3 && doc.isCSharp()) requestHighlights(d);
    if (d.highlightVersion != doc.version() && d.highlightAt == d.view.cursor && time_ - d.cursorMovedAt > 0.3) requestHighlights(d);
    if (signatureDirty_) {
        signatureDirty_ = false;
        requestSignatureHelp();
    }
    ImGui::PopFont();
}

// ============================================================================ input

void CodeEditor::handleKeyboard(OpenDoc& d) {
    ImGuiIO& io = ImGui::GetIO();
    CodeDocument& doc = *d.doc;
    const bool ctrl = io.KeyCtrl && !io.KeyAlt;  // AltGr = Ctrl+Alt types Polish letters, never a shortcut
    const bool shift = io.KeyShift;
    const bool alt = io.KeyAlt && !io.KeyCtrl;
    auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, true); };
    const TextPos before = d.view.cursor;
    const int versionBefore = doc.version();

    // ---- popups take their keys first
    if (completionOpen_ && !completionShown_.empty()) {
        const int count = static_cast<int>(completionShown_.size());
        if (pressed(ImGuiKey_DownArrow)) { completionSelected_ = (completionSelected_ + 1) % count; completionScroll_ = true; return; }
        if (pressed(ImGuiKey_UpArrow)) { completionSelected_ = (completionSelected_ + count - 1) % count; completionScroll_ = true; return; }
        if (pressed(ImGuiKey_PageDown)) { completionSelected_ = std::min(count - 1, completionSelected_ + 8); completionScroll_ = true; return; }
        if (pressed(ImGuiKey_PageUp)) { completionSelected_ = std::max(0, completionSelected_ - 8); completionScroll_ = true; return; }
        if (pressed(ImGuiKey_Tab) || pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) {
            acceptCompletion();
            signatureDirty_ = signatureOpen_;
            return;
        }
        if (pressed(ImGuiKey_Escape)) { closeCompletion(); return; }
    }
    if (actionsOpen_) {
        const int count = static_cast<int>(actions_.size());
        static int selected = 0;
        if (pressed(ImGuiKey_Escape)) { actionsOpen_ = false; return; }
        if (pressed(ImGuiKey_DownArrow)) { selected = (selected + 1) % std::max(1, count); return; }
        if (pressed(ImGuiKey_UpArrow)) { selected = (selected + count - 1) % std::max(1, count); return; }
        (void)selected;
    }
    if (pressed(ImGuiKey_Escape)) {
        if (signatureOpen_) signatureOpen_ = false;
        else if (hover_.visible) hover_.visible = false;
        else if (findOpen_) findOpen_ = false;
        else if (referencesOpen_) referencesOpen_ = false;
        else d.view.anchor = d.view.cursor;
        return;
    }

    // ---- files, find, language features
    if (ctrl && pressed(ImGuiKey_S)) {
        if (shift) saveAll();
        else saveDoc(d);
        return;
    }
    if (ctrl && pressed(ImGuiKey_W)) { closeDoc(active_); return; }
    if (ctrl && (pressed(ImGuiKey_Tab) || pressed(ImGuiKey_PageDown) || pressed(ImGuiKey_PageUp)) && docs_.size() > 1) {
        const int n = static_cast<int>(docs_.size());
        const bool back = (ImGui::IsKeyDown(ImGuiKey_Tab) && shift) || ImGui::IsKeyDown(ImGuiKey_PageUp);
        active_ = (active_ + (back ? n - 1 : 1)) % n;
        requestedTab_ = active_;
        focusText_ = true;
        return;
    }
    if (ctrl && (pressed(ImGuiKey_F) || pressed(ImGuiKey_H)) && !(shift && ImGui::IsKeyDown(ImGuiKey_F))) {
        findOpen_ = true;
        findFocus_ = true;
        replaceOpen_ = ImGui::IsKeyDown(ImGuiKey_H);
        if (d.view.cursor != d.view.anchor && d.view.cursor.line == d.view.anchor.line) {
            std::string sel = doc.textIn({d.view.cursor, d.view.anchor});
            std::strncpy(findBuffer_, sel.c_str(), sizeof(findBuffer_) - 1);
        }
        return;
    }
    if (pressed(ImGuiKey_F3)) { findNext(shift); return; }
    if (ctrl && pressed(ImGuiKey_G)) {
        gotoOpen_ = true;
        gotoBuffer_[0] = 0;
        return;
    }
    if (ctrl && pressed(ImGuiKey_Space)) {
        if (shift) requestSignatureHelp();
        else triggerCompletion(true);
        return;
    }
    if (ctrl && pressed(ImGuiKey_Period)) { requestCodeActions(); return; }
    if (ctrl && shift && pressed(ImGuiKey_F)) { requestFormat(); return; }
    if (pressed(ImGuiKey_F1)) { requestDocUrl(); return; }
    if (pressed(ImGuiKey_F2)) { beginRename(); return; }
    if (pressed(ImGuiKey_F8)) { gotoProblem(shift ? -1 : 1); return; }
    if (pressed(ImGuiKey_F12)) {
        if (shift) requestReferences();
        else requestDefinition(d.view.cursor);
        return;
    }
    if (ctrl && (pressed(ImGuiKey_Equal) || pressed(ImGuiKey_KeypadAdd))) { fontSize_ = std::min(40.0f, fontSize_ + 1); return; }
    if (ctrl && (pressed(ImGuiKey_Minus) || pressed(ImGuiKey_KeypadSubtract))) { fontSize_ = std::max(9.0f, fontSize_ - 1); return; }
    if (ctrl && pressed(ImGuiKey_0)) { fontSize_ = 16.0f; return; }

    // ---- editing
    // (Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z: the undo service, through undoStack_)
    if (ctrl && (pressed(ImGuiKey_Z) || pressed(ImGuiKey_Y))) {}
    else if (ctrl && pressed(ImGuiKey_A)) { d.view.anchor = {0, 0}; d.view.cursor = doc.endPos(); }
    else if (ctrl && pressed(ImGuiKey_C)) { copy(d, false); }
    else if (ctrl && pressed(ImGuiKey_X)) { copy(d, true); }
    else if (ctrl && pressed(ImGuiKey_V)) { paste(d); }
    else if (ctrl && pressed(ImGuiKey_D)) { duplicate(d); }
    else if (ctrl && shift && pressed(ImGuiKey_K)) { deleteLines(d); }
    else if (ctrl && pressed(ImGuiKey_Slash)) { toggleComment(d); }
    else if (alt && pressed(ImGuiKey_UpArrow)) { moveLines(d, -1); }
    else if (alt && pressed(ImGuiKey_DownArrow)) { moveLines(d, 1); }
    else if (pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) { insertNewline(d); }
    else if (pressed(ImGuiKey_Backspace)) { backspace(d, ctrl); }
    else if (pressed(ImGuiKey_Delete)) { deleteForward(d, ctrl); }
    else if (pressed(ImGuiKey_Tab)) {
        if (shift || (d.view.cursor.line != d.view.anchor.line)) indentLines(d, shift);
        else {
            int col = static_cast<int>(columnToX(doc.line(d.view.cursor.line), d.view.cursor.column) / charWidth_ + 0.5f);
            typeText(d, std::string(static_cast<size_t>(tabSize_ - col % tabSize_), ' '));
        }
    }
    // ---- moving
    else {
        TextPos c = d.view.cursor;
        const bool hasSel = d.view.cursor != d.view.anchor;
        const int page = std::max(1, static_cast<int>((textWindow_ ? textWindow_->InnerRect.GetHeight() : 400.0f) / lineHeight_) - 2);
        auto vertical = [&](int lines) {
            const std::string& from = doc.line(c.line);
            if (d.view.preferredX < 0) d.view.preferredX = columnToX(from, c.column);
            float keep = d.view.preferredX;
            int target = std::clamp(c.line + lines, 0, doc.lineCount() - 1);
            if (target == c.line) c.column = lines < 0 ? 0 : static_cast<int>(from.size());
            else c = {target, xToColumn(doc.line(target), keep)};
            d.view.cursor = c;
            if (!shift) d.view.anchor = c;
            d.view.preferredX = keep;
            d.view.scrollToCursor = true;
        };
        if (pressed(ImGuiKey_LeftArrow)) {
            if (hasSel && !shift) c = std::min(d.view.cursor, d.view.anchor);
            else if (ctrl) {
                TextPos p = c;
                const std::string& l = doc.line(p.line);
                if (p.column == 0) p = doc.prev(p);
                else {
                    int x = p.column;
                    while (x > 0 && l[static_cast<size_t>(x) - 1] == ' ') --x;
                    TextPos ws = wordStart(doc, {p.line, x});
                    p = ws.column < x ? ws : TextPos{p.line, std::max(0, x - 1)};
                }
                c = p;
            } else c = doc.prev(c);
            setCursor(d, c, shift);
        } else if (pressed(ImGuiKey_RightArrow)) {
            if (hasSel && !shift) c = std::max(d.view.cursor, d.view.anchor);
            else if (ctrl) {
                const std::string& l = doc.line(c.line);
                if (c.column >= static_cast<int>(l.size())) c = doc.next(c);
                else {
                    TextPos we = wordEnd(doc, c);
                    c = we.column > c.column ? we : doc.next(c);
                    while (c.column < static_cast<int>(l.size()) && l[static_cast<size_t>(c.column)] == ' ') ++c.column;
                }
            } else c = doc.next(c);
            setCursor(d, c, shift);
        } else if (pressed(ImGuiKey_UpArrow)) {
            if (ctrl) ImGui::SetScrollY(textWindow_, std::max(0.0f, textWindow_->Scroll.y - lineHeight_));
            else vertical(-1);
        } else if (pressed(ImGuiKey_DownArrow)) {
            if (ctrl) ImGui::SetScrollY(textWindow_, textWindow_->Scroll.y + lineHeight_);
            else vertical(1);
        } else if (pressed(ImGuiKey_PageUp)) {
            vertical(-page);
        } else if (pressed(ImGuiKey_PageDown)) {
            vertical(page);
        } else if (pressed(ImGuiKey_Home)) {
            if (ctrl) c = {0, 0};
            else {
                // smart home: the first non-blank character, then the line start
                const std::string& l = doc.line(c.line);
                int firstChar = static_cast<int>(l.find_first_not_of(" \t"));
                if (firstChar < 0) firstChar = static_cast<int>(l.size());
                c.column = c.column == firstChar ? 0 : firstChar;
            }
            setCursor(d, c, shift);
        } else if (pressed(ImGuiKey_End)) {
            c = ctrl ? doc.endPos() : TextPos{c.line, static_cast<int>(doc.line(c.line).size())};
            setCursor(d, c, shift);
        }
    }

    // ---- typed characters
    std::string typed;
    for (ImWchar ch : io.InputQueueCharacters) {
        if (ch < 32 || ch == 127) continue;
        if (io.KeyCtrl && !io.KeyAlt) continue;  // Ctrl+letter is a shortcut, not text
        appendUtf8(typed, ch);
    }
    io.InputQueueCharacters.resize(0);
    if (!typed.empty()) {
        // one character at a time: each may trigger something (completion, parameter hints)
        for (size_t i = 0; i < typed.size();) {
            size_t len = static_cast<size_t>(utf8Length(static_cast<unsigned char>(typed[i])));
            std::string one = typed.substr(i, len);
            i += len;
            typeText(d, one);
            if (!doc.isCSharp()) continue;
            const char c = one.size() == 1 ? one[0] : 'x';
            const bool word = isIdentifierChar(static_cast<unsigned char>(one[0])) || one.size() > 1;
            if (completionOpen_) {
                if (word) filterCompletion();
                else closeCompletion();
            }
            if (word && !completionOpen_ && wordStart(doc, d.view.cursor).column == d.view.cursor.column - static_cast<int>(one.size()) &&
                !(std::isdigit(static_cast<unsigned char>(c)))) {
                bool inComment = false;
                for (const Token& t : doc.lexicalTokens(d.view.cursor.line))
                    if (d.view.cursor.column - 1 >= t.start && d.view.cursor.column - 1 < t.end &&
                        (t.kind == TokenKind::Comment || t.kind == TokenKind::String || t.kind == TokenKind::XmlDoc))
                        inComment = true;
                if (!inComment) triggerCompletion(false, one);
            }
            if (c == '.' || c == '[' || c == '<' || c == '#') triggerCompletion(false, one);
            if (c == ' ') {
                // completion after `new `, `override `, ...
                TextPos p{d.view.cursor.line, d.view.cursor.column - 1};
                std::string word2 = doc.textIn(wordAt(doc, {p.line, std::max(0, p.column)}));
                TextPos ws = wordStart(doc, p);
                std::string prev = doc.textIn({ws, p});
                if (prev == "new" || prev == "override" || prev == "using" || prev == "is" || prev == "as" || prev == "case") triggerCompletion(true);
                (void)word2;
            }
            if (c == '(' || c == ',') requestSignatureHelp(one);
            else if (signatureOpen_) signatureDirty_ = true;
        }
    }

    if (doc.version() != versionBefore) {
        hover_.visible = false;
        if (signatureOpen_) signatureDirty_ = true;
        if (completionOpen_) filterCompletion();
    }
    if (d.view.cursor != before) {
        d.cursorMovedAt = time_;
        if (completionOpen_ && doc.version() == versionBefore) closeCompletion();
        if (signatureOpen_ && doc.version() == versionBefore) signatureDirty_ = true;
    }
}

void CodeEditor::handleMouse(OpenDoc& d, ImVec2 origin, float textX) {
    (void)origin;
    ImGuiIO& io = ImGui::GetIO();
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImRect inner = window->InnerRect;
    const ImVec2 mouse = io.MousePos;
    const bool hovered = ImGui::IsWindowHovered() && inner.Contains(mouse);
    const bool overText = hovered && mouse.x >= textX;
    CodeDocument& doc = *d.doc;
    const bool ctrl = io.KeyCtrl && !io.KeyAlt;

    if (overText) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        TextPos p = hitTest(d, mouse);
        closeCompletion();
        hover_.visible = false;
        actionsOpen_ = false;
        if (mouse.x < textX) {
            // gutter: the whole line
            setCursor(d, {std::min(p.line + 1, doc.lineCount() - 1), p.line + 1 < doc.lineCount() ? 0 : static_cast<int>(doc.line(p.line).size())}, false);
            d.view.anchor = {p.line, 0};
            if (io.KeyShift) d.view.anchor = std::min(d.view.anchor, d.view.cursor);
            mouseSelecting_ = true;
            clickCount_ = 3;
            clickWord_ = {{p.line, 0}, d.view.cursor};
        } else if (ctrl) {
            setCursor(d, p, false);
            requestDefinition(p);
            return;
        } else {
            const bool repeat = time_ - lastClickTime_ < io.MouseDoubleClickTime && p.line == lastClickPos_.line && std::abs(p.column - lastClickPos_.column) <= 1;
            clickCount_ = repeat ? (clickCount_ % 3) + 1 : 1;
            lastClickTime_ = time_;
            lastClickPos_ = p;
            if (clickCount_ == 1) {
                setCursor(d, p, io.KeyShift);
            } else if (clickCount_ == 2) {
                clickWord_ = wordAt(doc, p);
                if (clickWord_.empty()) clickWord_ = {p, doc.next(p)};
                d.view.anchor = clickWord_.start;
                d.view.cursor = clickWord_.end;
            } else {
                clickWord_ = {{p.line, 0}, p.line + 1 < doc.lineCount() ? TextPos{p.line + 1, 0} : TextPos{p.line, static_cast<int>(doc.line(p.line).size())}};
                d.view.anchor = clickWord_.start;
                d.view.cursor = clickWord_.end;
            }
            mouseSelecting_ = true;
        }
        d.cursorMovedAt = time_;
        signatureOpen_ = false;
    }
    if (mouseSelecting_) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            TextPos p = hitTest(d, ImVec2(std::max(mouse.x, textX), mouse.y));
            if (clickCount_ >= 2) {
                // extend by whole words / lines
                TextRange r = clickCount_ == 2 ? wordAt(doc, p) : TextRange{{p.line, 0}, {p.line, static_cast<int>(doc.line(p.line).size())}};
                if (p < clickWord_.start) {
                    d.view.anchor = clickWord_.end;
                    d.view.cursor = r.start;
                } else {
                    d.view.anchor = clickWord_.start;
                    d.view.cursor = std::max(r.end, clickWord_.end);
                }
            } else {
                d.view.cursor = p;
            }
            // drag beyond the edges: scroll
            if (mouse.y < inner.Min.y) ImGui::SetScrollY(std::max(0.0f, window->Scroll.y - lineHeight_));
            if (mouse.y > inner.Max.y) ImGui::SetScrollY(window->Scroll.y + lineHeight_);
            if (mouse.x > inner.Max.x) ImGui::SetScrollX(window->Scroll.x + charWidth_ * 2);
            if (mouse.x < textX && window->Scroll.x > 0) ImGui::SetScrollX(std::max(0.0f, window->Scroll.x - charWidth_ * 2));
        } else {
            mouseSelecting_ = false;
        }
    }

    // right click: the context menu
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        TextPos p = hitTest(d, mouse);
        TextPos a = std::min(d.view.cursor, d.view.anchor), b = std::max(d.view.cursor, d.view.anchor);
        if (!(a <= p && p <= b)) setCursor(d, p, false);
        ImGui::OpenPopup("##codecontext");
    }
    if (ImGui::BeginPopup("##codecontext")) {
        const bool server = lsp_ && lsp_->ready() && doc.isCSharp();
        if (ImGui::MenuItem(tr("Go to definition"), "F12", false, server)) requestDefinition(d.view.cursor);
        if (ImGui::MenuItem(tr("Find usages"), "Shift+F12", false, server)) requestReferences();
        if (ImGui::MenuItem(tr("Rename..."), "F2", false, server)) beginRename();
        if (ImGui::MenuItem(tr("Quick fixes..."), "Ctrl+.", false, server)) requestCodeActions();
        if (ImGui::MenuItem(tr("Documentation"), "F1")) requestDocUrl();
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Cut"), "Ctrl+X")) copy(d, true);
        if (ImGui::MenuItem(tr("Copy"), "Ctrl+C")) copy(d, false);
        if (ImGui::MenuItem(tr("Paste"), "Ctrl+V")) paste(d);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Toggle comment"), "Ctrl+/")) toggleComment(d);
        if (ImGui::MenuItem(tr("Format document"), "Ctrl+Shift+F", false, server)) requestFormat();
        ImGui::EndPopup();
    }

    // ctrl + wheel: text size
    if (hovered && ctrl && io.MouseWheel != 0) fontSize_ = std::clamp(fontSize_ + (io.MouseWheel > 0 ? 1.0f : -1.0f), 9.0f, 40.0f);

    // hover: after the mouse rests on a name or a problem
    const bool mouseMoved = mouse.x != lastMouse_.x || mouse.y != lastMouse_.y;
    lastMouse_ = mouse;
    if (overText && !ImGui::IsAnyMouseDown() && !mouseSelecting_) {
        TextPos p = hitTest(d, mouse);
        const std::string& line = doc.line(p.line);
        const bool onCode = mouse.x - textOrigin_.x < columnToX(line, static_cast<int>(line.size())) + charWidth_;
        if (mouseMoved) {
            if (p != mouseTextPos_) {
                mouseTextPos_ = p;
                mouseRestSince_ = time_;
            }
            if (hover_.visible && !hover_.windowHovered && hover_.screen.x >= 0 && !(hover_.range.start <= p && p <= hover_.range.end)) hover_.visible = false;
        }
        if (onCode && time_ - mouseRestSince_ > 0.45 && (!hover_.visible || !(hover_.range.start <= p && p <= hover_.range.end)) && hover_.requestedAt != p) {
            float y = textOrigin_.y + static_cast<float>(p.line + 1) * lineHeight_;
            requestHover(p, ImVec2(mouse.x, y));
        }
    } else if (!hovered && hover_.visible && !hover_.windowHovered && hover_.screen.x >= 0 && mouseMoved) {
        if (time_ - hover_.since > 0.3) hover_.visible = false;
    }
}

// ============================================================================ hover

void CodeEditor::requestHover(TextPos at, ImVec2 screen) {
    OpenDoc* d = active();
    if (!d) return;
    hover_.requestedAt = at;
    hover_.diagnosticCopies.clear();
    for (const Diagnostic& diag : d->doc->diagnostics) {
        TextRange r = diag.range;
        if (r.empty()) r.end = d->doc->next(r.end);
        if (r.start <= at && at <= r.end) hover_.diagnosticCopies.push_back(diag);
    }
    std::sort(hover_.diagnosticCopies.begin(), hover_.diagnosticCopies.end(), [](const Diagnostic& a, const Diagnostic& b) { return a.severity < b.severity; });
    hover_.markdown.clear();
    hover_.screen = screen;
    hover_.range = wordAt(*d->doc, at);
    if (!hover_.diagnosticCopies.empty()) {
        hover_.visible = true;
        hover_.since = time_;
    }
    if (!lsp_ || !lsp_->ready() || !d->doc->isCSharp() || hover_.range.empty()) return;
    if (hover_.request) lsp_->cancel(hover_.request);
    const fs::path file = d->doc->path();
    hover_.request = lsp_->request("textDocument/hover", {{"textDocument", textDocument(*d)}, {"position", position(at)}}, [this, file, pos = at](const Json& result, const Json*) {
        hover_.request = 0;
        OpenDoc* doc = active();
        if (!doc || doc->doc->path() != file || hover_.requestedAt != pos) return;
        const Json& contents = me::editor::at(result, "contents");
        std::string text;
        if (contents.is_string()) text = contents.get<std::string>();
        else if (contents.is_object()) text = contents.value("value", "");
        else if (contents.is_array())
            for (const Json& c : contents) text += (c.is_string() ? c.get<std::string>() : c.value("value", "")) + "\n\n";
        hover_.markdown = text;
        if (me::editor::at(result, "range").is_object()) hover_.range = toRange(me::editor::at(result, "range"));
        hover_.visible = !text.empty() || !hover_.diagnosticCopies.empty();
        hover_.since = time_;
    });
}

void CodeEditor::richText(const std::string& text, float wrapWidth, ImU32 color) {
    // inline markdown: `code`, **bold**, *em*, [link](url); wrapped at word boundaries
    struct Run {
        std::string text;
        int style = 0;  // 0 text, 1 code, 2 bold, 3 em, 4 link
        std::string url;
    };
    std::vector<Run> runs;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '`') {
            size_t end = text.find('`', i + 1);
            if (end != std::string::npos) {
                runs.push_back({text.substr(i + 1, end - i - 1), 1, {}});
                i = end + 1;
                continue;
            }
        }
        if (text.compare(i, 2, "**") == 0) {
            size_t end = text.find("**", i + 2);
            if (end != std::string::npos) {
                runs.push_back({text.substr(i + 2, end - i - 2), 2, {}});
                i = end + 2;
                continue;
            }
        }
        if (text[i] == '*' && i + 1 < text.size() && text[i + 1] != ' ') {
            size_t end = text.find('*', i + 1);
            if (end != std::string::npos) {
                runs.push_back({text.substr(i + 1, end - i - 1), 3, {}});
                i = end + 1;
                continue;
            }
        }
        if (text[i] == '[') {
            size_t close = text.find("](", i);
            size_t end = close == std::string::npos ? std::string::npos : text.find(')', close);
            if (end != std::string::npos) {
                runs.push_back({text.substr(i + 1, close - i - 1), 4, text.substr(close + 2, end - close - 2)});
                i = end + 1;
                continue;
            }
        }
        size_t next = text.find_first_of("`*[", i + 1);
        runs.push_back({text.substr(i, next == std::string::npos ? std::string::npos : next - i), 0, {}});
        i = next == std::string::npos ? text.size() : next;
    }
    const float startX = ImGui::GetCursorPosX();
    const float maxX = startX + wrapWidth;
    bool first = true;
    for (const Run& run : runs) {
        if (run.style == 1) ImGui::PushFont(font_, 0.0f);
        ImU32 c = run.style == 1 ? ui::syntaxColor(ui::Syntax::StringEscape) : run.style == 2 ? ui::color(ui::Role::Text) : run.style == 3 ? ui::color(ui::Role::Text, 0.85f)
                  : run.style == 4 ? ImGui::GetColorU32(ImGuiCol_TextLink) : color;
        // words (keep the spaces with them)
        size_t i = 0;
        while (i < run.text.size()) {
            size_t sp = run.text.find(' ', i);
            std::string word = run.text.substr(i, sp == std::string::npos ? std::string::npos : sp - i + 1);
            i = sp == std::string::npos ? run.text.size() : sp + 1;
            float w = ImGui::CalcTextSize(word.c_str()).x;
            if (!first) {
                ImGui::SameLine(0, 0);
                if (ImGui::GetCursorPosX() + w > maxX && ImGui::GetCursorPosX() > startX + 1) ImGui::NewLine();
            }
            first = false;
            if (ImGui::GetCursorPosX() < startX) ImGui::SetCursorPosX(startX);
            ImGui::PushStyleColor(ImGuiCol_Text, c);
            ImGui::TextUnformatted(word.c_str());
            ImGui::PopStyleColor();
            if (run.style == 4) {
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::SetTooltip("%s", run.url.c_str());
                }
                if (ImGui::IsItemClicked()) openUrl(run.url);
            }
        }
        if (run.style == 1) ImGui::PopFont();
    }
}

void CodeEditor::renderMarkdown(const std::string& markdown, float wrapWidth) {
    std::vector<std::string> lines;
    for (size_t start = 0;;) {
        size_t nl = markdown.find('\n', start);
        lines.push_back(markdown.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    std::string paragraph;
    auto flush = [&] {
        if (paragraph.empty()) return;
        richText(paragraph, wrapWidth, ui::color(ui::Role::Text));
        paragraph.clear();
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        if (line.rfind("```", 0) == 0) {
            flush();
            // code: highlighted like the editor
            ImGui::PushFont(font_, 0.0f);
            std::vector<Token> tokens;
            uint8_t state = 0;
            for (++i; i < lines.size() && lines[i].rfind("```", 0) != 0; ++i) {
                state = tokenizeCSharpLine(lines[i], state, tokens);
                ImVec2 pos = ImGui::GetCursorScreenPos();
                drawCodeLine(ImGui::GetWindowDrawList(), pos, lines[i], tokens);
                const float cw = ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.0f, "M").x;
                ImGui::Dummy(ImVec2(std::min(wrapWidth, static_cast<float>(visualColumns(lines[i])) * cw), ImGui::GetTextLineHeight()));
            }
            ImGui::PopFont();
            ImGui::Spacing();
            continue;
        }
        std::string trimmed = line;
        size_t s = trimmed.find_first_not_of(' ');
        trimmed = s == std::string::npos ? "" : trimmed.substr(s);
        if (trimmed.empty()) {
            flush();
            ImGui::Spacing();
            continue;
        }
        if (trimmed.rfind("- ", 0) == 0 || trimmed.rfind("* ", 0) == 0) {
            flush();
            ImGui::Bullet();
            ImGui::SameLine();
            richText(trimmed.substr(2), wrapWidth - ImGui::GetFontSize() * 1.5f, ui::color(ui::Role::Text));
            continue;
        }
        if (!paragraph.empty()) paragraph += ' ';
        paragraph += trimmed;
    }
    flush();
}

void CodeEditor::drawHover() {
    OpenDoc* d = active();
    if (!hover_.visible || !d) {
        hover_.windowHovered = false;
        return;
    }
    ImVec2 pos = hover_.screen.x >= 0 ? hover_.screen : ImVec2(caretScreen_.x, caretScreen_.y + lineHeight_);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(80, 10), ImVec2(680, 460));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetColorU32(ImGuiCol_PopupBg));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##codehover", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        const float wrap = 640.0f;
        for (const Diagnostic& diag : hover_.diagnosticCopies) {
            ImU32 color = diag.severity == 1 ? ui::color(ui::Role::Bad) : diag.severity == 2 ? ui::color(ui::Role::Warn) : ui::color(ui::Role::Info);
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            ImGui::TextUnformatted(diag.severity == 1 ? tr("Error") : diag.severity == 2 ? tr("Warning") : tr("Suggestion"));
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (!diag.code.empty()) {
                if (!diag.href.empty()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_TextLink));
                    ImGui::TextUnformatted(diag.code.c_str());
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (ImGui::IsItemClicked()) openUrl(diag.href);
                } else {
                    ImGui::TextDisabled("%s", diag.code.c_str());
                }
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
            ImGui::TextUnformatted(diag.message.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
        }
        if (!hover_.diagnosticCopies.empty() && !hover_.markdown.empty()) ImGui::Separator();
        if (!hover_.markdown.empty()) {
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase);
            renderMarkdown(hover_.markdown, wrap);
            ImGui::PopFont();
        }
        hover_.windowHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

// ============================================================================ completion list

void CodeEditor::drawCompletion(OpenDoc& d, ImVec2 caret) {
    (void)d;
    if (completionShown_.empty()) return;
    const float rowHeight = ImGui::GetTextLineHeightWithSpacing() + 2;
    const int rows = std::min(12, static_cast<int>(completionShown_.size()));
    const float width = 420.0f;
    ImVec2 pos(caret.x - 24, caret.y + lineHeight_ + 2);
    const ImVec2 display = ImGui::GetMainViewport()->Size;
    if (pos.y + rowHeight * static_cast<float>(rows) + 16 > ImGui::GetMainViewport()->Pos.y + display.y) pos.y = caret.y - rowHeight * static_cast<float>(rows) - 16;
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, rowHeight * static_cast<float>(rows) + 10), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetColorU32(ImGuiCol_PopupBg));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    ImVec2 listMax;
    if (ImGui::Begin("##codecompletion", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        for (int i = 0; i < static_cast<int>(completionShown_.size()); ++i) {
            const CompletionItem& item = completionItems_[static_cast<size_t>(completionShown_[static_cast<size_t>(i)])];
            ImGui::PushID(i);
            const bool selected = i == completionSelected_;
            ImVec2 rowPos = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##item", selected, ImGuiSelectableFlags_None, ImVec2(0, rowHeight - 2))) {
                completionSelected_ = i;
                acceptCompletion();
                focusText_ = true;
                ImGui::PopID();
                break;
            }
            if (selected && completionScroll_) {
                ImGui::SetScrollHereY(0.5f);
                completionScroll_ = false;
            }
            ImU32 kindColor;
            const char* letter = kindLetter(item.kind, kindColor);
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const float h = rowHeight - 2;
            draw->AddRectFilled(ImVec2(rowPos.x + 2, rowPos.y + 3), ImVec2(rowPos.x + h - 2, rowPos.y + h - 3), (kindColor & 0x00FFFFFF) | 0x40000000, ui::rounding(ui::Shape::Frame));
            ImVec2 ls = ImGui::CalcTextSize(letter);
            draw->AddText(ImVec2(rowPos.x + (h - ls.x) * 0.5f, rowPos.y + (h - ls.y) * 0.5f), kindColor, letter);
            draw->AddText(ImVec2(rowPos.x + h + 4, rowPos.y + (h - ImGui::GetTextLineHeight()) * 0.5f), ui::color(ui::Role::Text), item.label.c_str());
            if (!item.detail.empty()) {
                float dw = ImGui::CalcTextSize(item.detail.c_str()).x;
                float lw = ImGui::CalcTextSize(item.label.c_str()).x;
                float x = rowPos.x + width - 16 - dw;
                if (x > rowPos.x + h + 12 + lw) draw->AddText(ImVec2(x, rowPos.y + (h - ImGui::GetTextLineHeight()) * 0.5f), ui::color(ui::Role::TextDim), item.detail.c_str());
            }
            ImGui::PopID();
        }
        listMax = ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x, ImGui::GetWindowPos().y);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (!completionOpen_ || completionShown_.empty()) return;

    // documentation of the selected item, beside the list (asked for once the selection rests)
    const int index = completionShown_[static_cast<size_t>(std::min<int>(completionSelected_, static_cast<int>(completionShown_.size()) - 1))];
    if (completionDocFor_ != index) {
        completionDocFor_ = index;
        completionDoc_ = Json();
        completionSelectedAt_ = time_;
        completionResolveFor_ = -1;
    }
    if (completionResolveFor_ != index && time_ - completionSelectedAt_ > 0.12 && lsp_ && lsp_->ready()) {
        completionResolveFor_ = index;
        if (completionResolve_) lsp_->cancel(completionResolve_);
        completionResolve_ = lsp_->request("completionItem/resolve", completionItems_[static_cast<size_t>(index)].raw, [this, index](const Json& result, const Json*) {
            completionResolve_ = 0;
            if (completionDocFor_ == index) completionDoc_ = result;
        });
    }
    std::string detail = completionDoc_.is_object() ? completionDoc_.value("detail", "") : "";
    std::string docs;
    if (completionDoc_.is_object()) {
        const Json& doc = at(completionDoc_, "documentation");
        docs = doc.is_string() ? doc.get<std::string>() : doc.is_object() ? doc.value("value", "") : "";
    }
    const CompletionItem& item = completionItems_[static_cast<size_t>(index)];
    if (item.snippet && completionDoc_.is_null()) {
        const Json& doc = at(item.raw, "documentation");
        docs = doc.is_object() ? doc.value("value", "") : "";
        detail = item.detail;
    }
    if (detail.empty() && docs.empty()) return;
    ImGui::SetNextWindowPos(ImVec2(listMax.x + 2, listMax.y), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(200, 10), ImVec2(460, 400));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetColorU32(ImGuiCol_PopupBg));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
    if (ImGui::Begin("##codecompletiondoc", nullptr, flags | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (!detail.empty()) {
            ImGui::PushFont(font_, 0.0f);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 430);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::syntaxColor(ui::Syntax::Method)), "%s", detail.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
        }
        if (!docs.empty()) {
            ImGui::Spacing();
            renderMarkdown(docs, 430);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

// ============================================================================ parameter hints

void CodeEditor::requestSignatureHelp(const std::string& triggerChar) {
    OpenDoc* d = active();
    if (!d || !lsp_ || !lsp_->ready() || !d->doc->isCSharp()) return;
    syncDocuments();
    if (signatureRequest_) lsp_->cancel(signatureRequest_);
    Json context = {{"triggerKind", triggerChar.empty() ? (signatureOpen_ ? 3 : 1) : 2}, {"isRetrigger", signatureOpen_}};
    if (!triggerChar.empty()) context["triggerCharacter"] = triggerChar;
    signatureRequest_ = lsp_->request("textDocument/signatureHelp", {{"textDocument", textDocument(*d)}, {"position", position(d->view.cursor)}, {"context", context}},
                                      [this](const Json& result, const Json*) {
                                          signatureRequest_ = 0;
                                          const Json& signatures = at(result, "signatures");
                                          if (!signatures.is_array() || signatures.empty()) {
                                              signatureOpen_ = false;
                                              return;
                                          }
                                          signature_ = result;
                                          signatureOpen_ = true;
                                      });
}

void CodeEditor::drawSignatureHelp(ImVec2 caret) {
    const Json& signatures = at(signature_, "signatures");
    if (!signatures.is_array() || signatures.empty()) return;
    int activeSig = std::clamp(signature_.value("activeSignature", 0), 0, static_cast<int>(signatures.size()) - 1);
    const Json& sig = signatures[static_cast<size_t>(activeSig)];
    const int activeParam = sig.value("activeParameter", signature_.value("activeParameter", 0));
    const std::string label = sig.value("label", "");
    ImGui::PushFont(font_, fontSize_ * 0.9f);
    const float height = ImGui::GetTextLineHeightWithSpacing() * 3.2f;
    ImGui::PopFont();
    ImGui::SetNextWindowPos(ImVec2(caret.x - 8, caret.y - height - 6), ImGuiCond_Always, ImVec2(0, 0));
    ImGui::SetNextWindowSizeConstraints(ImVec2(120, 10), ImVec2(720, 300));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetColorU32(ImGuiCol_PopupBg));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 6));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##codesignature", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        if (signatures.size() > 1) {
            if (ui::smallButton("<")) signature_["activeSignature"] = (activeSig + static_cast<int>(signatures.size()) - 1) % static_cast<int>(signatures.size());
            ImGui::SameLine();
            ImGui::TextDisabled("%d/%d", activeSig + 1, static_cast<int>(signatures.size()));
            ImGui::SameLine();
            if (ui::smallButton(">")) signature_["activeSignature"] = (activeSig + 1) % static_cast<int>(signatures.size());
            ImGui::SameLine();
        }
        // the label with the current parameter highlighted
        int hs = -1, he = -1;
        const Json& params = at(sig, "parameters");
        const Json* currentParam = nullptr;
        if (params.is_array() && activeParam >= 0 && activeParam < static_cast<int>(params.size())) {
            currentParam = &params[static_cast<size_t>(activeParam)];
            const Json& l = at(*currentParam, "label");
            if (l.is_array() && l.size() == 2) {
                hs = l[0].get<int>();
                he = l[1].get<int>();
            } else if (l.is_string()) {
                size_t p = label.find(l.get<std::string>());
                if (p != std::string::npos) {
                    hs = static_cast<int>(p);
                    he = hs + static_cast<int>(l.get<std::string>().size());
                }
            }
        }
        ImGui::PushFont(font_, fontSize_ * 0.9f);
        if (hs >= 0 && he <= static_cast<int>(label.size())) {
            ImGui::TextUnformatted(label.c_str(), label.c_str() + hs);
            ImGui::SameLine(0, 0);
            ImGui::PushStyleColor(ImGuiCol_Text, ui::color(ui::Role::Highlight));
            ImGui::TextUnformatted(label.c_str() + hs, label.c_str() + he);
            ImGui::PopStyleColor();
            ImGui::SameLine(0, 0);
            ImGui::TextUnformatted(label.c_str() + he);
        } else {
            ImGui::TextUnformatted(label.c_str());
        }
        ImGui::PopFont();
        if (currentParam) {
            const Json& doc = at(*currentParam, "documentation");
            std::string text = doc.is_string() ? doc.get<std::string>() : doc.is_object() ? doc.value("value", "") : "";
            if (!text.empty()) renderMarkdown(text, 600);
        }
        const Json& sigDoc = at(sig, "documentation");
        std::string text = sigDoc.is_string() ? sigDoc.get<std::string>() : sigDoc.is_object() ? sigDoc.value("value", "") : "";
        if (!text.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::color(ui::Role::TextDim));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 600);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

// ============================================================================ quick fixes, rename, go to line

void CodeEditor::drawCodeActions() {
    if (!actionsOpen_) return;
    ImGui::SetNextWindowPos(ImVec2(caretScreen_.x, caretScreen_.y + lineHeight_), ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##codeactions", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::TextDisabled("%s", tr("Quick fixes"));
        for (size_t i = 0; i < actions_.size(); ++i) {
            const Json& action = actions_[i];
            std::string title = action.value("title", "?");
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(title.c_str(), i == 0) || (i == 0 && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)))) {
                actionsOpen_ = false;
                applyWorkspaceEdit(at(action, "edit"), "");
                focusText_ = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsWindowHovered()) actionsOpen_ = false;
    }
    ImGui::End();
}

void CodeEditor::drawRename() {
    if (!renameOpen_) return;
    ImGui::SetNextWindowPos(ImVec2(caretScreen_.x, caretScreen_.y + lineHeight_), ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##coderename", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::TextDisabled("%s", tr("Rename (Enter: in the whole project, Esc: cancel)"));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(320);
        if (ImGui::InputText("##name", renameBuffer_, sizeof(renameBuffer_), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
            renameOpen_ = false;
            focusText_ = true;
            if (OpenDoc* d = active(); d && lsp_ && lsp_->ready() && renameBuffer_[0]) {
                std::string name = renameBuffer_;
                lsp_->request("textDocument/rename", {{"textDocument", textDocument(*d)}, {"position", position(renameAt_)}, {"newName", name}},
                              [this, name](const Json& result, const Json* error) {
                                  if (error) {
                                      status_ = error->value("message", "rename failed");
                                      statusTime_ = time_;
                                      return;
                                  }
                                  applyWorkspaceEdit(result, trf("Renamed to {}", name));
                              });
            }
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            renameOpen_ = false;
            focusText_ = true;
        }
    }
    ImGui::End();
}

void CodeEditor::drawGotoLine() {
    if (!gotoOpen_) return;
    OpenDoc* d = active();
    if (!d) {
        gotoOpen_ = false;
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(caretScreen_.x, caretScreen_.y + lineHeight_), ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##codegoto", nullptr, flags)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::TextDisabled("%s", trf("Go to line (1-{})", d->doc->lineCount()).c_str());
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(120);
        if (ImGui::InputText("##line", gotoBuffer_, sizeof(gotoBuffer_), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal)) {
            int line = std::atoi(gotoBuffer_);
            if (line > 0) {
                setCursor(*d, {std::min(line, d->doc->lineCount()) - 1, 0}, false);
                d->view.centerCursor = true;
            }
            gotoOpen_ = false;
            focusText_ = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            gotoOpen_ = false;
            focusText_ = true;
        }
    }
    ImGui::End();
}

}  // namespace me::editor

#pragma once
// The Preferences window: the user's own settings of the editor (EditorSettings), the same for every project. Appearance
// (themes and fonts) is in ThemeEditor.cpp. Its undo history is shared ("preferences") with the AI Assistants window,
// whose options are preferences too.
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "EditorSettings.h"
#include "FontFiles.h"
#include "PanelContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Undo.h"
#include "me/render/Fonts.h"

namespace me::editor {

class CodeEditor;

class PreferencesPanel final : public Panel {
public:
    PreferencesPanel(PanelContext& context, CodeEditor& codeEditor) : Panel(context), codeEditor_(codeEditor) {}
    struct Host {
        std::function<void(render::UiFont which)> askFontFile;  // the system's file dialog; the answer: chooseFontFile()
        std::function<void(bool restart)> mcpChanged;           // undo changed the MCP options (restart: enabled or the port)
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;
    SnapshotUndo& undo() { return undo_; }

    // The theme of the settings, at the start of the editor; dpiScale: the monitor's.
    void loadTheme(float dpiScale);
    float dpiScale() const { return dpiScale_; }
    void applyFonts();  // loads the fonts of the settings when they changed; between ImGui frames
    void chooseFontFile(render::UiFont which, const std::filesystem::path& file);

private:
    nlohmann::json state();
    void restore(const nlohmann::json& state);
    void drawAppearance();
    void drawFontRow(render::UiFont which, const char* label, const char* tooltip);
    void applyThemeNamed(const std::string& name);
    std::filesystem::path themesFolder() const;
    FontChoice& fontSetting(render::UiFont which) {
        return which == render::UiFont::Interface ? context_.settings.interfaceFont : context_.settings.codeFont;
    }
    void chooseFont(render::UiFont which, FontChoice choice);

    CodeEditor& codeEditor_;
    Host host_;
    // themes
    float dpiScale_ = 1.0f;
    std::vector<ui::Theme> themes_;
    ui::Theme themeDraft_;            // being edited (applied live)
    bool themeEdited_ = false;        // the draft differs from the saved theme
    char themeName_[64] = {};
    // fonts
    FontChoice appliedFonts_[2];      // what is loaded: interface, code (render::UiFont)
    std::string fontProblem_[2];      // why the chosen font is not used, shown under its row
    std::vector<FontFace> fontList_;  // installed on this computer
    std::future<std::vector<FontFace>> fontScan_;
    char fontFilter_[64] = {};
    SnapshotUndo undo_{"Preferences", [this] { return state(); }, [this](const nlohmann::json& s) { restore(s); }};
};

}  // namespace me::editor

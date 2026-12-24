// Preferences > Appearance: the editor's theme. Built-in themes plus the user's own, which are
// JSON files in the editor's settings folder (Themes/<name>.json) - copy them to share a look.
// Every change is applied at once; "Save as new theme" keeps it. And the fonts of the interface and of code, which
// are the user's settings, not the theme's.
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>

#include <imgui.h>

#include "FontFiles.h"
#include "PreferencesPanel.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/core/Log.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"

namespace me::editor {
namespace fs = std::filesystem;

void PreferencesPanel::loadTheme(float dpiScale) {
    dpiScale_ = dpiScale;
    themes_ = ui::loadThemes(themesFolder());
    applyThemeNamed(context_.settings.theme);
}

void PreferencesPanel::applyThemeNamed(const std::string& name) {
    const ui::Theme* found = nullptr;
    for (const ui::Theme& t : themes_)
        if (t.name == name) found = &t;
    if (!found) found = &ui::builtinThemes().front();
    themeDraft_ = *found;
    themeEdited_ = false;
    ui::applyTheme(themeDraft_, dpiScale_);
}

// ---------------------------------------------------------------------------- fonts

void PreferencesPanel::applyFonts() {
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    for (const render::UiFont which : {render::UiFont::Interface, render::UiFont::Monospace}) {
        const int i = static_cast<int>(which);
        const FontChoice& choice = fontSetting(which);
        if (choice == appliedFonts_[i]) continue;
        appliedFonts_[i] = choice;  // also when it fails: tried once, not every frame
        fontProblem_[i].clear();
        if (choice.file.empty()) {
            render::resetUiFont(atlas, which);
        } else if (choice.file == FontChoice::kBundled) {
            render::setBundledUiFont(atlas, which);
        } else {
            const fs::path file = pathFromUtf8(choice.file);
            bool ok = false;
            for (const FontFace& face : readFontFile(file)) ok |= face.index == choice.face;  // checked first: ImGui trusts the file
            if (ok) {
                std::ifstream in(file, std::ios::binary);
                const std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
                ok = render::setUiFont(atlas, which, data.data(), data.size(), choice.face, choice.name.c_str());
            }
            if (!ok) {
                render::resetUiFont(atlas, which);
                fontProblem_[i] = trf("The font {} cannot be read: the default one is used.", choice.file);
                logWarn("{}", fontProblem_[i]);
            }
        }
    }
}

void PreferencesPanel::chooseFont(render::UiFont which, FontChoice choice) {
    fontProblem_[static_cast<int>(which)].clear();
    if (fontSetting(which) == choice) return;
    fontSetting(which) = std::move(choice);  // loaded before the next frame (applyFonts)
    undo_.changed(which == render::UiFont::Interface ? tr("Interface font") : tr("Code font"));
    context_.editor.saveEditorSettings();
}

void PreferencesPanel::chooseFontFile(render::UiFont which, const fs::path& file) {
    std::vector<FontFace> faces = readFontFile(file);
    std::string& problem = fontProblem_[static_cast<int>(which)];
    if (faces.empty()) {
        problem = trf("{} is not a font the editor can use (TrueType or OpenType with Latin letters).", pathToUtf8(file.filename()));
        return;
    }
    if (which == render::UiFont::Monospace) {
        std::erase_if(faces, [](const FontFace& f) { return !f.monospace; });
        if (faces.empty()) {
            problem = trf("{} cannot be used for code: its letters are not equally wide.", pathToUtf8(file.filename()));
            return;
        }
    }
    const FontFace& face = *regularFace(faces);
    chooseFont(which, {pathToUtf8(file), face.index, face.family});
}

void PreferencesPanel::drawFontRow(render::UiFont which, const char* label, const char* tooltip) {
    const bool code = which == render::UiFont::Monospace;
    const FontChoice& current = fontSetting(which);
    const char* bundled = code ? "DejaVu Sans Mono" : "DejaVu Sans";
    ImGui::PushID(static_cast<int>(which));
    ui::propertyRow(label, tooltip);
    const std::string shown = current.file.empty() ? tr("Default") : current.file == FontChoice::kBundled ? bundled : current.name.empty() ? current.file : current.name;
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, ImGui::GetFontSize() * 24));
    if (ImGui::BeginCombo("##font", shown.c_str(), ImGuiComboFlags_HeightLargest)) {
        if (ImGui::IsWindowAppearing()) {  // every time: fonts installed meanwhile
            fontFilter_[0] = 0;
            if (!fontScan_.valid()) fontScan_ = std::async(std::launch::async, [] { return listFonts(systemFontFolders()); });
            ImGui::SetKeyboardFocusHere();
        }
        if (fontScan_.valid() && fontScan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) fontList_ = fontScan_.get();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##filter", tr("search"), fontFilter_, sizeof(fontFilter_));
        const auto matches = [&](const std::string& name) {
            const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
            return std::search(name.begin(), name.end(), fontFilter_, fontFilter_ + std::strlen(fontFilter_), same) != name.end() || !fontFilter_[0];
        };
        if (matches(tr("Default")) && ImGui::Selectable(tr("Default"), current.file.empty())) chooseFont(which, {});
        if (ImGui::Selectable(tr("Choose a font file..."))) host_.askFontFile(which);
        if (matches(bundled)) {
            ImGui::SeparatorText(tr("Comes with the editor"));
            if (ImGui::Selectable(bundled, current.file == FontChoice::kBundled)) chooseFont(which, {FontChoice::kBundled, 0, bundled});
        }
        ImGui::SeparatorText(tr("Installed on this computer"));
        if (fontList_.empty()) ImGui::TextDisabled("%s", fontScan_.valid() ? tr("Looking for fonts...") : tr("No fonts found."));
        for (size_t i = 0; i < fontList_.size(); ++i) {
            const FontFace& face = fontList_[i];
            if ((code && !face.monospace) || !matches(face.family)) continue;
            const std::string file = pathToUtf8(face.file);
            const bool selected = current.file == file && current.face == face.index;
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(face.family.c_str(), selected)) chooseFont(which, {file, face.index, face.family});
            if (selected && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (const std::string& problem = fontProblem_[static_cast<int>(which)]; !problem.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color(ui::Role::Warn));
        ImGui::TextWrapped("%s", problem.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopID();
}

void PreferencesPanel::drawAppearance() {
    ImGui::SeparatorText(tr("Appearance"));
    bool apply = false;
    if (ui::beginProperties("##theme")) {
        ui::propertyRow(tr("Theme"), tr("Built-in themes and your own (saved in the editor's settings folder, Themes/)."));
        const std::string current = themeDraft_.name + (themeEdited_ ? " *" : "");
        if (ImGui::BeginCombo("##theme", current.c_str())) {
            bool separated = false;
            for (const ui::Theme& t : themes_) {
                if (!t.builtin && !separated) {
                    ImGui::SeparatorText(tr("Your themes"));
                    separated = true;
                }
                if (ImGui::Selectable(t.name.c_str(), t.name == context_.settings.theme)) {
                    context_.settings.theme = t.name;
                    context_.editor.saveEditorSettings();
                    applyThemeNamed(t.name);
                }
            }
            ImGui::EndCombo();
        }
        drawFontRow(render::UiFont::Interface, tr("Interface font"), tr("The font of the editor's windows and menus. Games keep their own."));
        drawFontRow(render::UiFont::Monospace, tr("Code font"), tr("The code editor, version control and shader code. Only fonts with equally wide letters."));
        ui::propertyRow(tr("Font size"));
        apply |= ui::sliderFloat("##font", &themeDraft_.fontSize, 12.0f, 22.0f, "%.0f px", 8.0f, 40.0f, 0.1f);
        ui::propertyRow(tr("Interface scale"), tr("On top of the monitor's scale: everything gets bigger or smaller."));
        apply |= ui::sliderFloat("##scale", &themeDraft_.uiScale, 0.75f, 1.5f, "%.2fx", 0.5f, 3.0f, 0.01f);
        ui::propertyRow(tr("Accent color"), tr("Selection, active buttons, checkboxes."));
        apply |= ImGui::ColorEdit4("##accent", &themeDraft_.accent.x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar);
        ui::propertyRow(tr("Corner rounding"), tr("Every kind of corner at once (0 = square everywhere). The kinds one by one: Corners below."));
        float rounding = themeDraft_.frameRounding;
        if (ui::sliderFloat("##rounding", &rounding, 0.0f, 8.0f, "%.0f", 0.0f, 12.0f, 0.1f)) {
            themeDraft_.frameRounding = themeDraft_.grabRounding = rounding;
            themeDraft_.windowRounding = themeDraft_.popupRounding = themeDraft_.tabRounding = rounding > 0.0f ? std::min(rounding + 1.0f, 12.0f) : 0.0f;
            themeDraft_.scrollbarRounding = rounding > 0.0f ? std::max(rounding, 2.0f) * 2.0f : 0.0f;
            themeDraft_.pillRounding = rounding > 0.0f ? 100.0f : 0.0f;
            themeDraft_.nodeRounding = themeDraft_.cardRounding = rounding > 0.0f ? std::min(rounding * 2.0f, 12.0f) : 0.0f;
            apply = true;
        }
        ui::propertyRow(tr("Spacing"));
        float spacing = themeDraft_.itemSpacingY;
        if (ui::sliderFloat("##spacing", &spacing, 2.0f, 10.0f, "%.0f", 0.0f, 20.0f, 0.1f)) {
            themeDraft_.itemSpacingY = spacing;
            themeDraft_.itemSpacingX = spacing + 3.0f;
            themeDraft_.framePaddingY = std::max(2.0f, spacing * 0.8f);
            themeDraft_.framePaddingX = themeDraft_.framePaddingY + 2.0f;
            apply = true;
        }
        ui::propertyRow(tr("Inspector name column"), tr("Share of the inspector's width for field names."));
        float column = themeDraft_.labelColumn * 100.0f;
        if (ui::sliderFloat("##column", &column, 20.0f, 60.0f, "%.0f%%", 15.0f, 70.0f, 0.5f)) {
            themeDraft_.labelColumn = column / 100.0f;
            apply = true;
        }
        ui::propertyRow(tr("Field borders"));
        bool borders = themeDraft_.frameBorder > 0;
        if (ImGui::Checkbox("##borders", &borders)) {
            themeDraft_.frameBorder = borders ? 1.0f : 0.0f;
            apply = true;
        }
        ui::endProperties();
    }
    // every kind of corner on its own (ui::rounding: ui::Shape)
    if (ImGui::TreeNode(tr("Corners"))) {
        if (ui::beginProperties("##corners")) {
            struct Corner {
                float* value;
                const char* name;
                const char* hint;
                float max;
            };
            const Corner corners[] = {
                {&themeDraft_.windowRounding, TR_NOOP("Windows"), TR_NOOP("Windows and areas inside them."), 12.0f},
                {&themeDraft_.frameRounding, TR_NOOP("Fields and buttons"), TR_NOOP("Also small boxes and markers."), 12.0f},
                {&themeDraft_.tabRounding, TR_NOOP("Tabs"), nullptr, 12.0f},
                {&themeDraft_.popupRounding, TR_NOOP("Menus, popups and tooltips"), TR_NOOP("Also panels floating over views."), 12.0f},
                {&themeDraft_.grabRounding, TR_NOOP("Slider grabs"), nullptr, 12.0f},
                {&themeDraft_.scrollbarRounding, TR_NOOP("Scrollbars"), nullptr, 12.0f},
                {&themeDraft_.pillRounding, TR_NOOP("Chips and badges"), TR_NOOP("\"Server + clients\" and other labels; at most half their height (the maximum is a pill)."), 20.0f},
                {&themeDraft_.nodeRounding, TR_NOOP("Graph nodes"), TR_NOOP("Shader Graph, VFX Graph, Terrain Graph, Animator, Audio Designer."), 16.0f},
                {&themeDraft_.cardRounding, TR_NOOP("Cards and pictures"), TR_NOOP("Thumbnails in the Project window, previews."), 16.0f},
            };
            if (themeDraft_.scrollbarRounding < 0.0f) themeDraft_.scrollbarRounding = std::max(themeDraft_.frameRounding, 2.0f) * 2.0f;  // was derived
            for (const Corner& c : corners) {
                ImGui::PushID(c.name);
                ui::propertyRow(tr(c.name), c.hint ? tr(c.hint) : nullptr);
                float shown = std::min(*c.value, c.max);
                if (ui::sliderFloat("##r", &shown, 0.0f, c.max, "%.0f", 0.0f, 100.0f, 0.1f)) {
                    *c.value = shown >= c.max && c.value == &themeDraft_.pillRounding ? 100.0f : shown;
                    apply = true;
                }
                ImGui::PopID();
            }
            ui::endProperties();
        }
        ImGui::TreePop();
    }
    // the main colors; every ImGui color below
    if (ImGui::TreeNode(tr("Colors"))) {
        static const std::pair<ImGuiCol, const char*> kMain[] = {
            {ImGuiCol_WindowBg, TR_NOOP("Window background")}, {ImGuiCol_MenuBarBg, TR_NOOP("Menu bar and toolbars")},
            {ImGuiCol_FrameBg, TR_NOOP("Fields")},             {ImGuiCol_Button, TR_NOOP("Buttons")},
            {ImGuiCol_Header, TR_NOOP("Selection")},           {ImGuiCol_Text, TR_NOOP("Text")},
            {ImGuiCol_TextDisabled, TR_NOOP("Dimmed text")},   {ImGuiCol_Border, TR_NOOP("Borders")},
            {ImGuiCol_Tab, TR_NOOP("Tabs")},                   {ImGuiCol_TabSelected, TR_NOOP("Selected tab")},
            {ImGuiCol_TitleBgActive, TR_NOOP("Title bar")},    {ImGuiCol_PopupBg, TR_NOOP("Menus and popups")},
        };
        if (ui::beginProperties("##colors")) {
            for (const auto& [col, name] : kMain) {
                ImGui::PushID(col);
                ui::propertyRow(tr(name));
                apply |= ImGui::ColorEdit4("##c", &themeDraft_.colors[col].x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar);
                ImGui::PopID();
            }
            ui::endProperties();
        }
        if (ImGui::TreeNode(tr("All colors"))) {
            if (ui::beginProperties("##all")) {
                for (int i = 0; i < ImGuiCol_COUNT; ++i) {
                    ImGui::PushID(i);
                    ui::propertyRow(ImGui::GetStyleColorName(i));
                    apply |= ImGui::ColorEdit4("##c", &themeDraft_.colors[i].x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar);
                    ImGui::PopID();
                }
                ui::endProperties();
            }
            ImGui::TreePop();
        }
        ImGui::TreePop();
    }
    if (apply) {
        themeEdited_ = true;
        ui::applyTheme(themeDraft_, dpiScale_);
    }

    // keep the changes: save as a new theme (or over your own)
    const bool own = !themeDraft_.builtin;
    if (themeEdited_) {
        ui::hint(own ? tr("Changed: save it, or save it as a new theme.") : tr("A built-in theme cannot be changed: save your changes as a new theme."));
        if (own && ui::button(tr("Save"), ui::Icon::Check)) {
            std::string error;
            if (ui::saveTheme(themesFolder(), themeDraft_, &error)) {
                themes_ = ui::loadThemes(themesFolder());
                themeEdited_ = false;
            } else {
                logError("{}", error);
            }
        }
        if (own) ImGui::SameLine();
        if (ui::button(tr("Revert"), ui::Icon::Refresh)) applyThemeNamed(context_.settings.theme);
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
    ImGui::InputTextWithHint("##newName", tr("new theme name"), themeName_, sizeof(themeName_));
    ImGui::SameLine();
    ImGui::BeginDisabled(themeName_[0] == 0);
    if (ui::button(tr("Save as new theme"), ui::Icon::Plus)) {
        ui::Theme copy = themeDraft_;
        copy.name = themeName_;
        copy.builtin = false;
        std::string error;
        if (ui::saveTheme(themesFolder(), copy, &error)) {
            themes_ = ui::loadThemes(themesFolder());
            context_.settings.theme = copy.name;
            context_.editor.saveEditorSettings();
            applyThemeNamed(copy.name);
            themeName_[0] = 0;
            logInfo("{}", trf("Theme saved: {}", pathToUtf8(themesFolder() / (copy.name + ".json"))));
        } else {
            logError("{}", error);
        }
    }
    ImGui::EndDisabled();
    if (own) {
        ImGui::SameLine();
        if (ui::button(tr("Delete theme..."), ui::Icon::Close)) ImGui::OpenPopup("##deleteTheme");
        bool confirmed = false;
        if (ImGui::BeginPopup("##deleteTheme")) {  // its file goes, and Ctrl+Z does not bring it back
            ImGui::TextUnformatted(trf("Delete the theme \"{}\"?", themeDraft_.name).c_str());
            confirmed = ui::button(tr("Delete"));
            ImGui::SameLine();
            if (ui::button(tr("Cancel")) || confirmed) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (confirmed) {
            ui::deleteTheme(themesFolder(), themeDraft_.name);
            themes_ = ui::loadThemes(themesFolder());
            context_.settings.theme = ui::builtinThemes().front().name;
            context_.editor.saveEditorSettings();
            applyThemeNamed(context_.settings.theme);
        }
    }
    ImGui::SameLine();
    if (ui::iconButton("##folder", ui::Icon::FolderOpen, tr("Open the themes folder (share a theme: copy its .json file)"))) {
        std::error_code ec;
        fs::create_directories(themesFolder(), ec);
        revealInFileManager(themesFolder());
    }
    if (ui::smallButton(tr("Reload themes from disk"))) {
        themes_ = ui::loadThemes(themesFolder());
        applyThemeNamed(context_.settings.theme);
    }
}

}  // namespace me::editor

#pragma once
// The editor's look and its building blocks, shared by the editor's own windows, the editor
// libraries of packages (C++) and the C# editor API (MultiEngine.Editor.Gui uses the same
// functions), so every window looks the same:
//
//   icons      vector icons drawn with ImDrawList (no font needed, sharp at any DPI)
//   toolbars   a strip at the top of a window: icon buttons, toggles, dropdowns, separators;
//              scrolls sideways (mouse wheel) when it does not fit
//   properties a two-column grid: label left, widget right (the inspector's layout)
//   headers    collapsible section headers with an icon and a "..." menu (component headers)
//   texts      empty-state messages and hints that wrap to the window instead of running out
//   themes     colors, rounding, spacing and font size (Edit > Preferences > Appearance);
//              built-in themes plus the user's own (JSON in the editor's settings folder)
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json_fwd.hpp>

namespace me::editor::ui {

// ============================================================================ icons

enum class Icon : uint8_t {
    None,
    Move, Rotate, Scale, World, Local, Snap, Eye, EyeOff, Lock, Unlock,
    Camera, Light, Plus, Minus, Search, Folder, FolderOpen, File, Script, Model, Texture, Prefab, Scene,
    Material, Audio, Animation, Text, Entity, Server, Client, Gear, Grid, List, Filter,
    ChevronRight, ChevronDown, Play, Pause, Stop, Step, Warning, Error, Info, Close, Refresh, Up, Dots,
    Window, Palette, Tool, Link, Check, Home, Package, Sort, Collapse, Expand, Static,
    Count
};

// Draws an icon centered at `center`, `size` pixels wide (the line width follows the size).
void drawIcon(ImDrawList* draw, Icon icon, ImVec2 center, float size, ImU32 color);
// A widget that draws its text with the draw list (an icon, a custom row) names the item just added with it for the
// editor's UI recording (editor_ui_tree for AI assistants, docs/design/agent-mode.md). Costs nothing otherwise: the text
// goes into ImGui's log, which is on only in the recorded frame.
void logItemText(const char* text);
// An icon as an item in the current line (the size of the current font by default).
void icon(Icon icon, ImU32 color = 0, float size = 0.0f);
// The icon for a kind of file (AssetType as int, see me/assets/AssetDatabase.h) and its color.
Icon assetIcon(int assetType);
ImU32 assetColor(int assetType);

// ============================================================================ buttons

// A square button with an icon. `active` draws it pressed (toggles). Returns true when clicked.
bool iconButton(const char* id, Icon icon, const char* tooltip = nullptr, bool active = false, float size = 0.0f);
// A button with an icon and a label (width > 0: at least that wide, content centered; -1: full width).
bool button(const char* label, Icon icon = Icon::None, const char* tooltip = nullptr, bool active = false, float width = 0.0f);
// A button as high as a line of text, for rows of lists and tables and next to text (its label sits on the
// line's text baseline).
bool smallButton(const char* label, const char* tooltip = nullptr);

// ============================================================================ toolbars

// A strip of buttons at the current position (usually the top of a window), full width. Items
// placed between begin/end flow left to right; when they do not fit, the strip scrolls with
// the mouse wheel (and shows a thin scrollbar). Always call endToolbar() if begin returned true.
bool beginToolbar(const char* id);
void endToolbar();
float toolbarHeight();
void toolbarSeparator();
// Toggle / button / dropdown items (label may be null: icon only). A dropdown returns true when
// clicked: open your popup then (ImGui::OpenPopup).
bool toolbarToggle(const char* id, Icon icon, const char* label, bool active, const char* tooltip = nullptr);
bool toolbarButton(const char* id, Icon icon, const char* label, const char* tooltip = nullptr);
bool toolbarDropdown(const char* id, Icon icon, const char* label, const char* tooltip = nullptr);
// Before any other widget placed in a toolbar (an input field, a combo): keeps the spacing.
void toolbarNextItem();
// Plain text in the toolbar (status, counts).
void toolbarText(const char* text, bool disabled = true);
// Moves the next items to the right edge (`width`: their total width). Ignored when there is no room.
void toolbarAlignRight(float width);

// ============================================================================ texts

// A centered, wrapped message for an empty window or list ("Nothing selected").
void emptyState(const char* title, const char* hint = nullptr, Icon icon = Icon::None);
// Wrapped secondary text.
void hint(const char* text);
// Wrapped text in a colored box: kind 0 = info, 1 = warning, 2 = error.
void helpBox(const char* text, int kind = 0);
// A small rounded label ("Server", "Client only", "3 selected").
void badge(const char* text, ImU32 color);
// The visible part of an ImGui label ("Name##id" -> "Name").
std::string visibleLabel(const char* label);

// ============================================================================ property grid

// Two columns: names left, widgets right. Every property: propertyRow(label) then one widget
// (its width is set to fill the column; pass a "##id" label to the widget).
bool beginProperties(const char* id);
void endProperties();
void propertyRow(const char* label, const char* tooltip = nullptr);
// (For full-width content such as buttons or warnings: endProperties(), draw it, beginProperties() again.)

// ============================================================================ section headers

struct HeaderResult {
    bool open = false;
    bool menu = false;  // the "..." button was clicked (open your popup)
};
// A collapsible header for a group of properties (a component). `subtitle` is drawn dimmed after
// the label; `color` tints the icon (0 = accent).
HeaderResult sectionHeader(const char* label, Icon icon, const char* subtitle = nullptr, bool defaultOpen = true, ImU32 color = 0,
                           bool withMenu = true);

// ============================================================================ themes

struct Theme {
    std::string name;
    bool light = false;                 // based on ImGui's light or dark colors
    ImVec4 colors[ImGuiCol_COUNT] = {};
    ImVec4 accent{0.29f, 0.56f, 0.94f, 1.0f};
    float fontSize = 16.0f;             // unscaled, in points
    float uiScale = 1.0f;               // on top of the monitor's DPI scale
    float windowRounding = 4.0f, frameRounding = 3.0f, tabRounding = 3.0f, grabRounding = 3.0f, popupRounding = 4.0f;
    float scrollbarRounding = -1.0f;  // < 0: follows the fields (max(frame, 2) x 2), as before the setting existed
    float pillRounding = 100.0f;      // chips and badges ("Server + clients"); at most half their height: large = a pill
    float nodeRounding = 6.0f;        // nodes of graph canvases (Shader Graph, VFX, Terrain Graph, Animator, Audio)
    float cardRounding = 6.0f;        // cards and pictures (Hub, Project window, previews, overlays in views)
    float framePaddingX = 6.0f, framePaddingY = 4.0f, itemSpacingX = 8.0f, itemSpacingY = 5.0f;
    float windowBorder = 1.0f, frameBorder = 0.0f;
    float labelColumn = 0.4f;           // property grid: share of the width for names
    bool builtin = false;               // shipped with the editor (cannot be overwritten or deleted)
};

const std::vector<Theme>& builtinThemes();

// Corner rounding of the editor's shapes, from the current theme (in pixels, with the monitor's and the theme's
// scale). Every rectangle the editor and its packages draw takes its rounding from here (or from ImGui's style),
// never from a number in the code: a theme with no rounding is square everywhere. Guarded by a test
// (editor_tools_tests: "rounding comes from the theme").
enum class Shape {
    Frame,      // fields, buttons, small boxes and markers
    Window,     // windows and child areas
    Popup,      // popups, tooltips, floating panels over views
    Tab,
    Grab,       // slider grabs, small bars
    Scrollbar,
    Pill,       // chips and badges: pass their height (clamped to half of it)
    Node,       // nodes of graph canvases (multiply by the canvas zoom)
    Card,       // cards, thumbnails and pictures
};
float rounding(Shape shape, float height = 0.0f);
// The current theme (after applyTheme).
const Theme& currentTheme();
// Makes `theme` the editor's look. dpiScale: the monitor's content scale.
void applyTheme(const Theme& theme, float dpiScale);
// Accent color of the current theme (selection, active toggles, links).
ImU32 accentColor(float alpha = 1.0f);

nlohmann::json themeToJson(const Theme& theme);
bool themeFromJson(const nlohmann::json& json, Theme& out);
// User themes: <folder>/<name>.json. Returns the built-in ones followed by the user's.
std::vector<Theme> loadThemes(const std::filesystem::path& folder);
bool saveTheme(const std::filesystem::path& folder, const Theme& theme, std::string* error = nullptr);
bool deleteTheme(const std::filesystem::path& folder, const std::string& name);

}  // namespace me::editor::ui

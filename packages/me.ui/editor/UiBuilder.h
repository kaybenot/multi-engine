#pragma once
// The UI Builder (Window > UI > UI Builder): edits a .meui document - hierarchy, a canvas at any
// resolution (presets, or drag the frame's corner to see how the layout reacts to resizing),
// selection with move / resize handles and anchor markers, and an inspector for every part of an
// element (layout, style per state, content, bindings, events, reactions, navigation) and of the
// document (scaler, style sheets, tokens, classes, variables, navigation). A .meuss style sheet
// opens in the same window: its tokens and classes, previewed on sample controls.
//
// Saving writes the file and reloads it everywhere it is shown, also in a running play mode.
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiModel.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/Undo.h"
#include "me/ui/UiSystem.h"

namespace me::editor {

class EditorContext;

namespace uib {

// Shared widgets of the builder's panels (UiBuilderPanels.cpp).
bool inputText(const char* label, std::string& value, const char* hint = nullptr);
bool inputMultiline(const char* label, std::string& value, float height);
bool assetField(EditorContext& context, const char* label, me::ui::AssetId& id, AssetType type);
bool colorEdit(const char* label, me::ui::Color& c);

}  // namespace uib

class UiBuilder {
public:
    explicit UiBuilder(EditorContext& context);
    ~UiBuilder();

    void open(const std::filesystem::path& file);
    void draw(bool& visible);
    void onFilesChanged();
    bool dirty() const { return document_.dirty(); }
    bool focused() const { return focused_; }  // handles Ctrl+S / Ctrl+Z itself
    const std::filesystem::path& file() const { return file_; }
    bool save();  // the document's save (false and logged when the file could not be written)

    // The element at a path of child indices (root = empty), nullptr if gone.
    me::ui::ElementDesc* element(const std::vector<int>& path);
    me::ui::ElementDesc* selected() { return element(selection_); }

private:
    friend struct BuilderPanels;
    enum class Mode { None, Document, StyleSheet };

    // ---- files and history
    void load(const std::filesystem::path& file);
    std::string snapshot() const;
    void restore(const std::string& text);
    void commitIfChanged();
    void undo();
    void redo();
    void markChanged() { ++editVersion_; }

    // ---- window parts
    void drawToolbar();
    void drawHierarchy();
    void drawHierarchyNode(me::ui::ElementDesc& e, std::vector<int>& path);
    void drawAddMenu(const std::vector<int>& parentPath);
    void drawCanvas();
    void drawSelectionOverlay(ImDrawList* d, ImVec2 origin, float unit);
    void drawInspector();
    void drawStyleSheet();
    void drawProblems();
    void handleShortcuts();

    // ---- edits
    std::vector<int> addElement(const std::vector<int>& parentPath, me::ui::ElementType type);
    void deleteSelected();
    void duplicateSelected();
    void moveElement(const std::vector<int>& from, const std::vector<int>& toParent, int index);
    void wrapSelected();
    std::string uniqueName(const std::string& base) const;
    void createSceneEntity();

    // ---- preview
    void rebuildPreview();
    int nodeFor(const std::vector<int>& path) const;
    bool pathOfNode(int node, std::vector<int>& out) const;
    int pickNode(me::ui::Vec2 p) const;

    EditorContext& context_;
    Mode mode_ = Mode::None;
    std::filesystem::path file_;
    me::ui::AssetId asset_ = 0;
    me::ui::DocumentDesc doc_;
    me::ui::StyleSheetDesc sheet_;
    std::vector<std::string> loadWarnings_;
    bool focused_ = false;
    // the file's history (its JSON text), the unsaved marker, Ctrl+S, the question before unsaved changes are lost
    editor::AssetDocument document_;
    bool write(std::string* error);  // the file, then every view showing it reloads
    uint64_t editVersion_ = 1, previewVersion_ = 0;
    std::filesystem::file_time_type fileTime_{};

    // selection: child indices from the root; the style state edited
    std::vector<int> selection_;
    int styleState_ = 0;  // index into me::ui::kStateNames
    int sheetClass_ = -1; // style sheet mode: the class edited (-1: tokens)
    int docClass_ = -1;   // document classes: the class edited
    bool documentTab_ = false;

    // canvas
    int resolution_ = 0;            // preset index; -1 = custom
    me::ui::Vec2 customSize_{1920, 1080};
    float zoom_ = 0.0f;             // 0 = fit
    ImVec2 pan_{0, 0};
    bool interactive_ = false;      // the preview takes clicks and typing (no events)
    bool showBounds_ = true;
    bool dragging_ = false;
    int dragHandle_ = -1;           // -1 none, 0..7 resize handles, 8 move, 9 frame corner
    ImVec2 dragStart_;
    me::ui::LayoutDesc dragLayout_;
    me::ui::Vec2 dragFrame_;

    // the animation timeline (UiBuilderPanels.cpp): the animation it shows, its selected key, the playhead
    struct Timeline {
        std::string animation;  // the animation's name ("" = none yet)
        int key = -1;           // the selected key (index into its keys)
        int drag = -1;          // a key being dragged
        int menuLane = -1;      // the lane whose key's menu is open (its property can be removed)
        float time = 0.0f;      // the playhead: seconds from the start, the delay included
        bool scrubbing = false; // the playhead is being dragged
        bool playing = false;
        int drawnFrame = -1;    // the ImGui frame the lanes were last drawn in: a key nobody sees is not deleted
        bool showing = false;   // the preview shows the animation at the playhead (on the selected element)
    };
    Timeline timeline_;

    // preview
    struct SheetResources;
    std::unique_ptr<me::ui::WorldResources> resources_;
    std::unique_ptr<SheetResources> sheetResources_;
    me::ui::UiInstance preview_;
    std::vector<std::vector<int>> nodePaths_;  // preview node -> element path (template insides: the Template's)
    std::string pendingRename_;
};

}  // namespace me::editor

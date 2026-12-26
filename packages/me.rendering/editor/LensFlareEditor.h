#pragma once
// Lens flares in the editor (part of RenderingEditor.cpp): .lensflare assets in the Create menus and their inspector. An
// edited look goes to the views at once and is written when the mouse lets go.
#include <filesystem>
#include <functional>
#include <unordered_map>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/rendering/LensFlare.h"

namespace me::editor {

class LensFlareEditor {
public:
    /// A field that picks an asset of one kind.
    using AssetCombo = std::function<bool(const char* id, uint64_t& value, AssetType type)>;
    void attach(EditorContext& context, AssetCombo combo) {
        context_ = &context;
        combo_ = std::move(combo);
    }
    /// A new file in `folder`: one of the engine's looks (lensFlarePresets()).
    void drawCreateMenu(const std::filesystem::path& folder);
    void inspector(const AssetInfo& info);
    /// Writes what was edited (call when no widget is being dragged).
    void save();
    /// Files changed on disk: read again, but for a look that is being edited.
    void filesChanged();
    bool customizeField(const FieldDesc& field, FieldWidget& out) const;

private:
    struct Edit {
        LensFlareLook look;
        bool dirty = false;
    };
    Edit& editable(const AssetInfo& info);
    void changed(AssetId id);
    bool elementFields(LensFlareElement& e);

    EditorContext* context_ = nullptr;
    AssetCombo combo_;
    std::unordered_map<AssetId, Edit> edits_;
};

}  // namespace me::editor

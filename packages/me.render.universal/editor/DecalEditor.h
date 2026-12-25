#pragma once
// Decals in the editor (docs/design/decals.md): Entity > Decal, the tool that puts one where the mouse points, the component
// in the inspector, its box in the scene view. Part of the package's editor library (ReflectionProbeEditor.cpp hands it the calls).
#include <cstdint>
#include <memory>
#include <unordered_map>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/SceneTools.h"

namespace me {
struct MeshData;
}

namespace me::editor {

class DecalEditor {
public:
    void attach(EditorContext& context);
    void drawMenu();  // Menu::Entity
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, FieldWidget& out);
    void drawSceneOverlay(const SceneOverlay& view);
    void registerPaletteTools(ScenePalette& palette);

private:
    struct Surface {
        bool hit = false;
        Vec3 position, normal{0, 1, 0};
    };
    Surface surfaceUnder(const SceneToolInput& view);
    std::shared_ptr<const MeshData> meshOf(uint64_t id);
    void place(const SceneToolInput& view);
    void drawOptions();
    void create(const Vec3* position, const Vec3& normal);
    bool materialPicker();
    void saveOptions();

    EditorContext* context_ = nullptr;
    std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> meshes_;  // what was pointed at since the tool was picked
    // what the tool puts down
    uint64_t material_ = 0;
    float width_ = 1.0f, height_ = 1.0f, depth_ = 0.5f;
    float turn_ = 0.0f;  // degrees around the surface's normal
    bool randomTurn_ = false;
};

}  // namespace me::editor

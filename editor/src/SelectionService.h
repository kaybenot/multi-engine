#pragma once
// What is selected in the editor (docs/design/architecture-audit.md, stage 6: the services of EditorApp).
//
// Either entities of the viewed world or a file of the project. Of the entities one is the primary one: the
// Inspector shows it and the gizmo moves it; the others (Ctrl / Shift+click in the Hierarchy, a box in the Scene
// view) follow it in operations on the selection. While a file is shown the entities are remembered but do not
// count as selected: clicking an entity again brings them back.
//
// The service knows nothing about the scene: the owner tells it when entities die (dropDead) and keeps the list
// in step with the world once a frame (sync).
#include <filesystem>
#include <vector>

#include "me/core/Types.h"

namespace me {
class World;
}

namespace me::editor {

class SelectionService {
public:
    // ---- entities
    // The primary entity as chosen last, also while a file is shown. Most code wants entity() or hasEntity().
    EntityId primary() const { return primary_; }
    // The entity in the Inspector: primary(), or none while a file is shown.
    EntityId entity() const { return showsFile_ ? kInvalidEntity : primary_; }
    bool hasEntity() const { return primary_ != kInvalidEntity && !showsFile_; }
    bool isPrimary(EntityId e) const { return e == primary_ && !showsFile_; }
    // Whether `e` is the primary entity or one of the others (never while a file is shown).
    bool contains(EntityId e) const;
    // Every selected entity, the primary one among them; empty while a file is shown.
    std::vector<EntityId> entities() const;
    // The list as kept (valid after sync()): what a box selection adds to.
    const std::vector<EntityId>& list() const { return list_; }

    // One entity (or none): it becomes the primary one and the Inspector shows entities again. The list follows
    // at the next sync().
    void select(EntityId e);
    // Replaces the selection; the last one becomes the primary entity.
    void selectAll(const std::vector<EntityId>& entities);
    // A click on an entity in a list: plain replaces the selection, Ctrl toggles `e`, Shift selects the range from
    // the last clicked entity to `e` in `order` (with Ctrl: adds it). kInvalidEntity: nothing is selected.
    void click(EntityId e, bool ctrl, bool shift, const std::vector<EntityId>* order = nullptr);
    void clearEntities();  // no primary entity, no others
    // The primary entity alone, leaving the list and what the Inspector shows as they are (a scene was replaced,
    // an entity was duplicated in place of the old one).
    void setPrimary(EntityId e) { primary_ = e; }
    void dropPrimary() { primary_ = kInvalidEntity; }
    void forget(EntityId e);  // the entity was destroyed
    // Entities that no longer live in `world` leave the selection (undo, a script rebuild, the end of play mode).
    void dropDead(const World& world);
    // Once a frame, before the selection is used as a list: dead entities leave it and it always holds the primary
    // one. Play mode (`playing`) has one selected entity and no list.
    void sync(const World& world, bool playing);

    // ---- the file
    const std::filesystem::path& file() const { return file_; }
    bool showsFile() const { return showsFile_; }  // the Inspector shows the file (or nothing), not an entity
    bool hasFile() const { return showsFile_ && !file_.empty(); }
    void selectFile(const std::filesystem::path& path);  // empty: no file, entities again
    void fileMoved(const std::filesystem::path& from, const std::filesystem::path& to);
    void showEntities() { showsFile_ = false; }  // the entities count again (the gizmo was grabbed)

    void reset();  // nothing selected (a project closes)

private:
    EntityId primary_ = kInvalidEntity;
    std::vector<EntityId> list_;
    EntityId anchor_ = kInvalidEntity;  // Shift+click selects from here
    std::filesystem::path file_;
    bool showsFile_ = false;
};

}  // namespace me::editor

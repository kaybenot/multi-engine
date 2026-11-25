#pragma once
// Clips (.clip) for tools: what an entity tree can animate, giving parts an AnimationTarget, and the
// animation_clip tool for AI assistants (create / change a clip from JSON, list fields, sample values).
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

#include "me/animation/ClipSource.h"
#include "me/editor/EditorTools.h"
#include "me/world/World.h"

namespace me::editor {

class EditorContext;

// What clips can animate on the tree under `root` (the root and its Attachment parts, any depth):
// [{entity, name, target: "self" | id | null (no AnimationTarget yet), components: [{component, fields:
// [{field, type}]}]}].
nlohmann::json addressableFields(const World& world, EntityId root);
// The parts of the tree under `root`, root first (Attachment, any depth).
std::vector<EntityId> entityTree(const World& world, EntityId root);
// The entity's AnimationTarget id (added with a new random id when it has none). 0 for the root (self).
uint64_t ensureTarget(World& world, EntityId root, EntityId part);
// The part of a tree with this AnimationTarget id (kInvalidEntity: none); 0 = the root.
EntityId findTarget(const World& world, EntityId root, uint64_t target);
// The entity's name (Name component), or "#id".
std::string entityName(const World& world, EntityId e);

// The animation_clip tool (the package registers it).
ToolDesc clipTool(EditorContext*& context);

}  // namespace me::editor

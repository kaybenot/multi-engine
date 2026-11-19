#pragma once
// The component types as a tree of groups, for everything that lets the user pick one (Inspector > Add Component,
// the Component menu): first "Game (C#)" with the game's own groups ([Component(Category = "Combat/Weapons")]),
// then the engine's groups (ComponentDesc::category, set by the packages: "Rendering/Lights", "Physics", ...).
// Components without a category go to "Other". Groups and components are sorted by name ("Other" last).
#include <functional>
#include <string>
#include <vector>

#include "me/world/ComponentRegistry.h"

namespace me::editor {

struct ComponentTreeNode {
    std::string name;  // shown (an engine group's English name: translate it with tr(); a game group as written)
    std::string key;   // stable, untranslated: "game", "game/Combat", "engine/Rendering/Lights" (remembered open state)
    bool game = false;
    std::vector<ComponentTreeNode> groups;
    std::vector<const ComponentDesc*> items;
    size_t count() const;  // components in it and below
};

// `include`: which components take part (e.g. not those the entity has already).
ComponentTreeNode componentTree(const ComponentRegistry& registry, const std::function<bool(const ComponentDesc&)>& include);

// The group path of a component as shown in search results: "Game (C#) / Combat / Weapons", "Rendering / Lights".
// translate: the engine's group names through tr().
std::string componentGroupPath(const ComponentDesc& desc, bool translate = true);

// A group's name as shown: "Game (C#)" and the engine's groups translated, the game's own as written.
std::string componentGroupLabel(const ComponentTreeNode& group);

// Search: every component whose name, full type name or group path contains `filter` (lower case), in tree order.
std::vector<const ComponentDesc*> searchComponentTree(const ComponentTreeNode& root, const std::string& lowerFilter);

}  // namespace me::editor

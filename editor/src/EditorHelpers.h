#pragma once
// Small helpers shared by the editor's panels (defined in EditorPanels.cpp).
#include <string>
#include <string_view>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/world/World.h"

namespace me::editor {

std::string_view componentShortName(std::string_view full);  // "Game.Health" -> "Health"
std::string toLowerCase(std::string s);
// Components of an entity in display order: Name, Transform, Model, ServerOnly/ClientOnly/Static, the rest by name.
std::vector<ComponentId> sortedEntityComponents(const World& world, EntityId e);
// Its Name, else the model's file name, else "Entity #12".
std::string entityDisplayName(const World& world, EntityId e);
// Looks like part of the level (something to see or collide with, without game data, that does not
// move): the editor suggests marking it Static (package me.netcode), so it is never replicated.
bool staticCandidate(const World& world, EntityId e);
const char* assetTypeName(AssetType type);  // translated ("Model", "Prefab", ...)
// The Project window caches what is in the folders (ContentBrowser.cpp): read them again.
void invalidateFolderListings();
// Stops watching the project's folder for changes (the project closes: its folder may be moved or deleted).
void stopWatchingProjectFolder();

// Asset fields (AssetPicker.cpp): mask = bits (1 << AssetType), 0 = any kind of file.
bool assetTypeAllowed(uint32_t mask, AssetType type);
std::string assetTypesText(uint32_t mask);           // "Prefab", "Material / Shader Graph"
uint32_t assetTypesFromName(std::string_view field);  // a guess for untyped fields ("enemyPrefab" -> Prefab)

}  // namespace me::editor

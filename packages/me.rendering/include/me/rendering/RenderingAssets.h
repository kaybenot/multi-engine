#pragma once
// The assets of package me.rendering that the AssetManager keeps (me/assets/AssetManager.h): .foliage files,
// volume profiles and the files a renderer draws from - meshes (MeshData, Library/Imported/<id>.mesh), textures
// (TextureData, <id>.tex), materials (MaterialFile, the .mat file), compiled shader graphs (CompiledShader,
// <id>.shader) and compiled visual effects (vfx::CompiledEffect, <id>.vfxc). Their loaders are registered when
// the package starts and taken away when it ends; the accessors below register them at first use for code that
// has no package object (tests, tools).
//
// Meshes and textures are what a renderer uploads and then needs no more: their types have small budgets, so
// the copies in main memory go soon after the upload (and are shared by the renderers that ask meanwhile).
#include <cstdint>
#include <memory>
#include <vector>

#include "me/rendering/Foliage.h"

namespace me {

// A .foliage file in memory.
struct FoliageAsset {
    std::vector<FoliageInstance> instances;
};

// The instances of a .foliage asset: read at first use, again when the file changes (AssetManager::pollChanges).
// Null when there is no such asset or its file cannot be read.
std::shared_ptr<const FoliageAsset> foliageAsset(uint64_t id);

void registerRenderingAssetLoaders();
void unregisterRenderingAssetLoaders();

}  // namespace me

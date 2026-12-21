#pragma once
// The assets of package me.rendering that the AssetManager keeps (me/assets/AssetManager.h): .foliage files,
// render textures, volume profiles and the files a renderer draws from - meshes (MeshData, Library/Imported/<id>.mesh), textures
// (TextureData, <id>.tex), materials (MaterialFile, the .mat file), compiled shader graphs (CompiledShader,
// <id>.shader) and compiled visual effects (vfx::CompiledEffect, <id>.vfxc). Their loaders are registered when
// the package starts and taken away when it ends; the accessors below register them at first use for code that
// has no package object (tests, tools).
//
// Meshes and textures are what a renderer uploads and then needs no more: their types have small budgets, so
// the copies in main memory go soon after the upload (and are shared by the renderers that ask meanwhile).
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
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

// A .rendertexture file: a texture that cameras draw into (Camera::targetTexture) and that materials and UI images
// show like any other texture: mirrors, monitors of security cameras, minimaps, portals. The file only says how big
// it is; the picture is made every frame by the camera. JSON: {"version": 1, "width": 512, "height": 512}.
struct RenderTextureAsset {
    static constexpr uint32_t kMinSize = 1, kMaxSize = 8192;
    uint32_t width = 512, height = 512;  // pixels (clamped to kMinSize..kMaxSize when read)
};
// Parses the JSON of a .rendertexture (missing values keep the defaults). False with `error` for what is not JSON.
bool parseRenderTexture(std::string_view text, RenderTextureAsset& out, std::string* error = nullptr);
std::string renderTextureJson(const RenderTextureAsset& asset);
bool readRenderTexture(const std::filesystem::path& file, RenderTextureAsset& out, std::string* error = nullptr);
bool writeRenderTexture(const std::filesystem::path& file, const RenderTextureAsset& asset, std::string* error = nullptr);
// The render texture asset `id`: read at first use, again when the file changes. Null when `id` is no render
// texture of the active project (another kind of asset, a missing file, no project).
std::shared_ptr<const RenderTextureAsset> renderTextureAsset(uint64_t id);

void registerRenderingAssetLoaders();
void unregisterRenderingAssetLoaders();

}  // namespace me

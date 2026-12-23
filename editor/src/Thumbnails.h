#pragma once
// Small pictures of assets for the content browser: 3D models, materials, shader graphs and
// prefabs are rendered (lit, from above at an angle), textures are scaled down on the CPU.
//
// Every thumbnail is a 128 x 128 tile of one atlas image (one ImGui texture). Tiles are made on
// demand - get() for an asset that has none queues it - a few per frame, and reused least
// recently used first when the atlas is full. A tile is re-made when its source files change
// (checked about once a second while it is shown).
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "me/assets/AssetDatabase.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {

class Thumbnails {
public:
    static constexpr uint32_t kTile = 128;
    static constexpr uint32_t kTilesPerRow = 16;
    static constexpr uint32_t kAtlas = kTile * kTilesPerRow;  // 2048 x 2048, 256 tiles

    ~Thumbnails();
    bool init(rhi::Device& context, const std::string& shaderDirectory, std::string* error);
    void shutdown();
    // The project changed (opened / closed): forget everything.
    void setAssets(const AssetDatabase* assets);

    // Whether this kind of asset gets a picture.
    static bool supports(AssetType type);
    // The asset's picture: true with the texture and its UVs once made (else it is queued).
    bool get(const AssetInfo& asset, ImTextureRef& texture, ImVec2& uv0, ImVec2& uv1);
    // Re-make a thumbnail (and what depends on it) the next time it is shown.
    void invalidate(AssetId id);
    void invalidateAll();

    // Makes queued thumbnails (call inside the frame's command recording).
    void render(rhi::CommandList& cmd, uint32_t frameIndex);

private:
    struct Entry {
        int tile = -1;
        uint64_t stamp = 0;     // source files when it was made
        uint64_t lastUsed = 0;  // frame
        double checked = 0;     // when the stamp was last compared
        bool ready = false;
        bool queued = false;
        bool failed = false;    // nothing to show (missing mesh, ...): keeps the icon
    };
    struct Source;  // what to draw for an asset

    uint64_t stampOf(const AssetInfo& asset) const;
    bool sourceOf(const AssetInfo& asset, Source& out) const;
    int allocateTile(AssetId forAsset);
    bool renderModel(rhi::CommandList& cmd, uint32_t frameIndex, const Source& source, int tile);
    bool renderTexture(rhi::CommandList& cmd, AssetId texture, int tile);
    void copyTargetToTile(rhi::CommandList& cmd, int tile);
    void prepareAtlas(rhi::CommandList& cmd);

    rhi::Device* ctx_ = nullptr;
    std::unique_ptr<render::SceneRenderer> renderer_;
    render::MeshHandle sphere_ = 0;  // the preview mesh of materials and shader graphs
    const AssetDatabase* assets_ = nullptr;
    rhi::Texture atlas_ = {};
    rhi::TextureView atlasView_ = {};
    uint64_t atlasSet_ = 0;  // ImGui texture (uiAddTexture)
    bool atlasReady_ = false;                    // cleared and in SHADER_READ_ONLY layout
    std::unordered_map<AssetId, Entry> entries_;
    std::vector<AssetId> tiles_;                 // which asset owns each tile (0 = free)
    std::vector<AssetId> queue_;
    uint64_t frame_ = 0;
};

}  // namespace me::editor

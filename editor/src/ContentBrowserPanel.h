#pragma once
// The Project window (ContentBrowser.cpp): the project's files as a folder tree and a grid of pictures. What it does with
// files (rename, move, delete, open) is the editor's, with its undo steps.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "PanelContext.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Types.h"

namespace me::editor {

class ProjectLayoutPanel;
class Thumbnails;

class ContentBrowserPanel final : public Panel {
public:
    ContentBrowserPanel(PanelContext& context, ProjectLayoutPanel& layout) : Panel(context), layout_(layout) {}
    struct Host {
        std::function<void(const std::filesystem::path& folder)> createItems;  // the menu items that create a file (shared with Assets)
        std::function<void()> importFiles;  // the system's file dialog
        std::function<void(const std::filesystem::path& path)> askDelete;
        std::function<bool(const std::filesystem::path& from, const std::filesystem::path& toFolder)> move;
        std::function<bool(const std::filesystem::path& from, const std::string& newName)> rename;
        std::function<void(const std::filesystem::path& path)> duplicate;
        std::function<void(const std::filesystem::path& file)> openPrefab;  // in the Scene view
        std::function<void(AssetId asset)> placeAsset;                      // in front of the Scene view's camera
        std::function<bool(EntityId e, const std::filesystem::path& folder)> prefabFromEntity;
        std::function<void(AssetId model, const std::filesystem::path& folder)> prefabFromModel;
        std::function<void(AssetId id)> assetChanged;  // on disk: the renderer and the pictures read it again
        std::function<Thumbnails*()> thumbnails;       // the files' pictures (null: they failed to start)
        // A package's mark on a file (version control: changed, new, conflict). False: none.
        std::function<bool(const std::filesystem::path& path, uint32_t& color, const char*& tooltip)> fileBadge;
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;

    const std::filesystem::path& folder() const { return folder_; }  // the open one (empty: no project was opened yet)
    void showFolder(const std::filesystem::path& folder) { folder_ = folder; }

private:
    void drawFolderTree(const std::filesystem::path& folder, const char* label);
    void drawGrid();
    void drawFolderMenu(const std::filesystem::path& folder);
    void drawItemMenu(const std::filesystem::path& path);
    bool acceptMoveDrop(const std::filesystem::path& targetFolder);
    void beginRename(const std::filesystem::path& path, bool isDirectory);

    ProjectLayoutPanel& layout_;
    Host host_;
    std::filesystem::path folder_;
    char filter_[64] = {};
    int kind_ = -1;  // AssetType shown (search), -1 = all
    bool listView_ = false;
    float tileSize_ = 84.0f;
    std::filesystem::path renaming_;
    char renameBuffer_[256] = {};
    bool renameFocus_ = false;
};

}  // namespace me::editor

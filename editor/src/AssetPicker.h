#pragma once
// Asset fields (AssetPicker.cpp): a reference to a file of the project, with a picker of the files that fit. Used by the
// Inspector and by C# editor windows.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include <imgui.h>

#include "PanelContext.h"

namespace me {
struct AssetInfo;
}

namespace me::editor {

class Thumbnails;

class AssetPicker {
public:
    explicit AssetPicker(PanelContext& context) : context_(context) {}
    struct Host {
        std::function<Thumbnails*()> thumbnails;  // the files' pictures (null: they failed to start)
        std::function<void(const std::filesystem::path& folder)> showFolder;  // in the Project window
    };
    void setHost(Host host) { host_ = std::move(host); }

    // The field of an asset id; mask = the kinds of files it takes (assetTypeAllowed). Returns true if changed.
    bool field(const char* id, uint64_t& value, uint32_t mask, bool readOnly = false);
    // The asset's thumbnail (or its kind's icon) in a rectangle of the current window.
    void drawPicture(const AssetInfo* info, ImVec2 min, ImVec2 max, float rounding);

private:
    void showInProject(const AssetInfo& info);

    PanelContext& context_;
    Host host_;
    std::string filter_;
    bool grid_ = true;
};

}  // namespace me::editor

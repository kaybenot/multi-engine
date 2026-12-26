#pragma once
// The project's maps being edited: Project Settings > Maps and Window > Server > Maps show the same page. A change is
// written when the edit is finished (MapService::save), as part of the "projectSettings" undo history.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "PanelContext.h"
#include "me/maps/MapCells.h"
#include "me/maps/Maps.h"

namespace me::editor {

class AssetPicker;

class MapsPanel final : public Panel {
public:
    MapsPanel(PanelContext& context, AssetPicker& assets) : Panel(context), assets_(assets) {}
    struct Host {
        std::function<void(std::function<void()>)> runOrAskToSave;  // before other cells replace the open scene
        std::function<Vec3()> placementPoint;                       // where a new spawn point goes: in front of the Scene view's camera
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;  // Window > Server > Maps
    void drawPage();       // the page itself, in whatever window is open
    void select(const std::string& map) { selected_ = map; }

private:
    void drawCells(const MapDefinition& map);  // the cells of a streaming map

    AssetPicker& assets_;
    Host host_;
    std::vector<MapDefinition> maps_;
    std::string defaultMap_;
    std::string selected_;
    bool dirty_ = false;       // changed, not written yet (the mouse is still down)
    uint64_t revision_ = 0;    // MapService::revision() of maps_
    // the cell map of the selected streaming map
    std::string indexOf_;      // which map's index is loaded ("" = none)
    uint64_t indexRevision_ = 0;
    CellIndex index_;
    CellRegion region_{{0, 0}, {0, 0}};
    bool dragging_ = false;
    CellCoord dragStart_;
};

}  // namespace me::editor

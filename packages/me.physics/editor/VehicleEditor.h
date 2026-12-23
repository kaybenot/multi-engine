#pragma once
// Vehicles in the editor: the Inspector's fields and buttons, the wheels in the scene view, the tool for AI assistants.
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"

namespace me {
class ClientHost;
}

namespace me::editor {

bool customizeVehicleField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out);
// Below the fields of a Vehicle or a VehicleWheel. True: something changed.
bool drawVehicleExtras(EditorContext& context, World& world, EntityId e, const ComponentDesc& c);
// The wheels of the selected vehicle (of every one with `all`): their place at rest and how far they move.
void drawVehicles(const SceneOverlay& view, ClientHost* viewer, bool all);
void registerVehicleTool(EditorContext& context, ToolRegistry& tools);

}  // namespace me::editor

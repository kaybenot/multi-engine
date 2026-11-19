#include "me/vfx/VfxComponents.h"

#include "me/assets/AssetDatabase.h"
#include "me/world/ComponentRegistry.h"

namespace me {

void registerVfxComponents(ComponentRegistry& registry) {
    // Everything replicates: the server decides what plays (and with which values) for everyone.
    registry.add<VisualEffect>(kVisualEffectName, {
                                                      ME_FIELD_ASSET(VisualEffect, asset, Reliable, ME_ASSET_TYPE(VisualEffect)),
                                                      ME_FIELD(VisualEffect, flags, UInt, Reliable),
                                                      ME_FIELD(VisualEffect, playRate, Float, Reliable),
                                                      ME_FIELD(VisualEffect, seed, UInt, Reliable),
                                                      ME_FIELD(VisualEffect, restart, UInt, Reliable),
                                                      ME_FIELD(VisualEffect, properties, String, Reliable),
                                                  });
    // where the editor lists them (Add Component, the Component menu); editor metadata only
    registry.setCategory(kVisualEffectName, "Effects");
}

}  // namespace me

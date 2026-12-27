// The lighting pass of the deferred path for leaves (materials of the type Leaves: also curtains, paper, ...): deferred.slang with
// the light that comes through a thin surface (me_surface_types.slang). A shader of its own, so that standard surfaces
// do not pay for it. Drawn only when a view has such materials.
#define ME_SURFACE_TYPE 2  // ME_SURFACE_LEAVES
#include "deferred.slang"

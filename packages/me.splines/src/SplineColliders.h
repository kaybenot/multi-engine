#pragma once
// What me.splines places and bends, for physics and navigation meshes (me/physics/StaticColliders.h). Counted, so every
// package object registers and removes it.

namespace me {

void registerSplineColliders();
void unregisterSplineColliders();

}  // namespace me

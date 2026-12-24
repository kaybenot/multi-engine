#pragma once
// Positions between the engine and Detour (package me.navigation). The engine's copy of Detour works in doubles
// (cmake/DependenciesCore.cmake), so a mesh is as precise far from the origin as next to it.
#include "me/core/Types.h"

namespace me::nav {

// A position as Detour takes it: `const DtPos p(position); query.closestPointOnPoly(ref, p, ...)`.
struct DtPos {
    double v[3];
    explicit DtPos(const WorldPosition& p) : v{p.exactX(), p.exactY(), p.exactZ()} {}
    operator const double*() const { return v; }
};

inline WorldPosition fromDt(const double* p) { return WorldPosition::at(p[0], p[1], p[2]); }

}  // namespace me::nav

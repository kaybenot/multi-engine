#pragma once
// Erosion shared by the brushes (TerrainBrushes.h) and terrain generators (package
// me.terrain.graph): hydraulic erosion by water drops and thermal erosion (material sliding off
// slopes steeper than the talus angle). Both work on a grid of heights - a whole terrain or any
// part of one - and are deterministic: the same heights, drops and settings give the same result
// bit for bit, on any machine.
//
//   hydraulic  each drop runs down the slope for up to `lifetime` steps of one sample, picking up
//              sediment where it speeds up and leaving it where it slows down or climbs. The drops
//              run one after another, in the order given (the caller decides where they start).
//   thermal    each iteration moves material from every sample to its lower neighbors where the
//              drop is steeper than the talus angle. All samples are updated from the heights of
//              the previous iteration, so the result of a sample depends only on what is within
//              `iterations` samples of it: a part of a larger grid with that much margin around it
//              gives the same heights as the whole grid.
#include <cstdint>
#include <functional>
#include <vector>

#include "me/core/Export.h"
#include "me/terrain/TerrainData.h"

namespace me {

// Heights, row major: index = z * width + x; samples `cell` meters apart.
struct ErosionGrid {
    float* heights = nullptr;
    int width = 0, height = 0;
    float cell = 1.0f;
};

struct ErosionDrop {
    float x = 0, z = 0;    // start, in samples of the grid
    float weight = 1.0f;   // 0..1: how much it erodes (brush masks)
};

struct HydraulicSettings {
    int lifetime = 40;            // steps (samples) a drop runs at most
    float inertia = 0.05f;        // 0: straight down the slope, 1: keeps its direction
    float capacity = 4.0f;        // sediment a drop carries per unit of speed, water and slope
    float minCapacity = 0.01f;
    float depositRate = 0.3f;     // 0..1 of the excess sediment left per step
    float erodeRate = 0.3f;       // 0..1 of the free capacity taken per step
    float evaporate = 0.02f;      // 0..1 of the water lost per step
    float gravity = 4.0f;
};

// Optional outputs (width x height each, added to; nullptr: not wanted).
struct HydraulicMaps {
    float* flow = nullptr;        // drop steps through each sample
    float* deposition = nullptr;  // meters of sediment left
    float* wetness = nullptr;     // water that passed (drops lose water as they run)
};

// Runs the drops over the grid. They stop at the edges of `bounds` (samples; drops never leave it).
// core: when only the samples of a rectangle matter, drops end as soon as they cannot get there any more.
ME_EXPORT void erodeHydraulic(const ErosionGrid& grid, const TerrainRect& bounds, const std::vector<ErosionDrop>& drops,
                              const HydraulicSettings& settings, HydraulicMaps* maps = nullptr, const TerrainRect* core = nullptr);

// `iterations` passes of thermal erosion over the samples of `rect` (nothing moves across its edge:
// no material is lost). amount(x, z): 0..0.25 of the excess moved per pass towards each lower
// neighbor (nullptr: 0.25 everywhere, the stable maximum). debris (width x height, added to; nullptr: not wanted): meters of material
// that slid onto each sample.
ME_EXPORT void erodeThermal(const ErosionGrid& grid, const TerrainRect& rect, float talusDegrees, int iterations,
                            const std::function<float(int x, int z)>& amount = nullptr, float* debris = nullptr);

}  // namespace me

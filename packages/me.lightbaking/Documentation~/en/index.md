# Light Baking

Turns a map into the scene its light is baked in. Lightmaps and light probes start from the same one, so they agree about the map's light.

The package is for engine and package programmers (C++). It adds no components or windows of its own yet.

## What is baked

| | In the bake when |
|---|---|
| Models and foliage | the entity is **Static** and its **Light Baking** component does not exclude it |
| Terrains | always, unless a **Light Baking** component excludes them |
| Lights | their **Mode** is Mixed (only the light that bounces) or Baked (all of it) |
| Ambient Light | always: the light of the sky |

Surfaces reflect the color of their material: `_BaseColor`, `_BaseMap` and the entity's tint and Material Values. `_EmissionColor` and `_EmissionMap` make them give off light. A material with alpha clipping lets light through its holes.

A shader whose color comes from other properties counts as its tint alone.

## Collecting a map

```cpp
#include "me/lightbaking/BakeScene.h"
using namespace me::lightbaking;

BakeScene scene;
collectBakeScene(world, {.origin = center, .range = 200.0f}, scene, &error);   // the thread that owns the world

raytracing::RaySceneData data;
raytracing::buildRayScene(scene.desc, {.trees = tracer->needsTrees()}, data, &error);   // any thread
```

From here on it is [ray tracing](package:me.raytracing). `surfaceLight(result)` turns the result of a probe into the light an object can bring along. `scene.notes` lists what could not be used, such as a model whose file is missing.

Bakes are kept next to the map: `lightFolder(map, assets)` gives `Assets/Maps/Overworld.light` for `Overworld.map`.

## Taking the noise out

```cpp
#include "me/lightbaking/Denoise.h"

std::vector<float> clean;
if (!denoise({DenoiseKind::Light, width, height, pixels, valid}, clean, &error)) logWarn("{}", error);   // a worker thread
```

`pixels` is linear RGB, `valid` marks the texels that lie on a surface. `DenoiseKind::Direction` is for directional values from -1 to 1. If it fails, `clean` is the image as it was, with its empty texels filled. The editor has a denoiser (Open Image Denoise); a game has none, unless it sets one with `setDenoiser`.

## Geometry of other packages

A package that draws something without a Model component adds it to bakes with `addBakeGeometrySource` (`me/rendering/BakeGeometry.h`), as terrains do. Vegetation and models placed along splines are not in the bake yet.

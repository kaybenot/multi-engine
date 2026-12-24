# Depth for far views

A camera with a far clip of tens of kilometers (a world of many terrains, [terrain streaming](terrain-streaming.md)) needs a
depth buffer that still tells surfaces apart out there. Package `me.render.universal`. Status: **implemented 2026-12-23**.

## The problem

A perspective depth buffer stores roughly `1 - near / distance`. At 30 km with a near plane of 0.1 m that is 0.9999967, and
32-bit floats just below 1 are 6e-8 apart: two surfaces have to be about 500 m apart to get different values. Mountains
flicker through each other, water through its shore.

## Approaches

- **Moving the near plane out**: only moves the problem, and near things get cut off.
- **Logarithmic depth**: needs the depth written in every fragment shader (no early depth test) or errors on large triangles.
- **Splitting the view** into a near and a far part: twice the passes, and every screen-space effect has to know.
- **Reversed depth** (chosen): 1 at the near plane, 0 at the far plane. The stored value becomes about `near / distance`,
  and floats have the same relative precision everywhere near 0, so the error is a fixed part of the distance: millimeters at
  30 km. It costs nothing.

## Design

- `SceneView::projection` stays what `perspective()` makes, so cameras, editor tools and picking do not change.
  `SceneView::depthProjection()` is what the renderer draws with (`reversedDepth()` in `Math.h`). It is made from the near and far
  planes again rather than from the matrix, in which a far plane beyond a few kilometers is lost in rounding.
- Only the camera's depth is reversed. Shadow maps stay ordinary: their lights are orthographic or short-ranged.
- Shaders ask `lib/me_depth.slang` (`meDepthIsFar`, `meDepthInFront`, `ME_DEPTH_NEAR`, `ME_DEPTH_FAR`) instead of comparing
  with 1. The matrices of the frame (`meFrame`) match the buffer, so rebuilding positions and `meLinearEyeDepth` work unchanged.
- The depth test of a material keeps its meaning: *Less Equal* is "nearer or the same". `compareOp()` turns it around for the camera.
- The occlusion pyramid keeps the smallest value (the farthest). Its test allows a relative error now, not a fixed one, which
  would be hundreds of meters far away.
- The corner rays of shadow cascades and light clusters and the camera's far culling plane come from the reversed matrix too:
  with a far plane at 100 km they were off by up to a tenth.

## What changes for shaders of games

A custom shader or a Custom Function node that reads the *raw* scene depth sees 1 near and 0 far, and the sky is `raw <= 0`
(`meDepthIsFar(raw)`), not `raw >= 1`. *Eye* and *Linear 0-1* depth and world positions are the same as before. In C#,
`RenderContext.GetCamera` gives the projection the depth is drawn with.

## Tests

`render_tests`: `testReversedProjection` (values up to a far plane of 1000 km, orthographic and oblique projections, the same frustum)
and `testFarDepth`: a wall 0.01 % of the distance behind another one, up to 80 km away, is hidden in every pixel, in forward, MSAA, GPU
culled and deferred drawing. The pictures of the full GPU run before and after were compared: at most 0.15 % of the pixels of any
picture differ visibly, at edges and in reflections.

## Open

The defaults of the far clip (2000 m for cameras, 4000 m in the Scene view) did not change. Distances themselves are still 32-bit
floats: see the stage about very large distances in [terrain streaming](terrain-streaming.md).

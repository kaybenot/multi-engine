# HDR on the display

Status: **written; works on a real HDR monitor** (§6). How it looks there has not been judged yet. Affects: `me.graphics` (`Hdr.h`, the swapchain, the window), `me.graphics.webgpu` (browsers), `me.render.universal` (tone curves, the camera's picture), `me.rendering` (`DisplaySettings` in C#), the frame generators of `me.upscaling.*`, Project Settings → Player.

## 1. The problem

The renderer works in linear half floats until tonemapping, and then everything went into 0..1 and an 8-bit window. An HDR monitor shows highlights several times brighter than white: the sun on water, lamps, sparks. The game has to say how bright white is, how bright the display can get, and has to work the same where there is no HDR.

## 2. Decisions

1. **Off unless the project turns it on**, and with HDR off nothing changes: the same formats, shaders and passes. The pictures of the renderer's tests are the same byte for byte.
2. **Tonemapping knows the display.** The curve is extended to the display's peak inside the grading LUT; it is not an "inverse tonemapping" of the SDR picture. Up to middle gray the picture is the SDR one, so shadows and faces look alike on both.
3. **The UI is drawn as before.** The scene and the UI are put together in a half float picture of sRGB-encoded values that go on above 1, where 1 is the UI's white. Blending there gives the same edges and transparency as an SDR window. A last pass (`DisplayPass`, `display.slang`) turns it into the display's signal. Considered: drawing the UI straight into a PQ swapchain (transparent parts blend wrongly) and in linear light (every half-transparent panel changes its look).
4. **The window follows the display.** The state is read every frame. HDR turned off in Windows, the window moved to another monitor, a swapchain that cannot be made: the next frame is an ordinary one, and HDR comes back by itself when it can.
5. **Nits only at the edges.** The renderer knows *headroom* (peak / paper white) and *scale* (paper white / UI white); only the last pass knows nits.

## 3. Encodings

| | Format | When |
|---|---|---|
| HDR10 | `RGB10A2`, Rec.2020, PQ (`HDR10_ST2084`) | the choice on Windows and Linux: 4 bytes per pixel, and the only one all frame generators take |
| scRGB | `RGBA16F`, linear, 1 = 80 nits (`EXTENDED_SRGB_LINEAR`) | macOS; elsewhere when the driver has no HDR10 |
| Browser | `RGBA16F` canvas with extended tone mapping | where the browser says `dynamic-range: high` |

`--hdr=off|on|hdr10|scrgb|simulate` on a game's command line overrides the setting. `simulate` takes the whole HDR path and shows an SDR signal of it: values above white are cut off. It exists for development and tests.

HDR10 and scRGB signals are for a picture with Rec.709 colors: the renderer has no wider gamut, so none is made up. HDR10 metadata (`VK_EXT_hdr_metadata`) names the paper white and the peak the picture was made for.

## 4. Brightness

- **The display** comes from SDL: whether HDR is on, SDR white, headroom. What the numbers mean differs per system (`hdrDisplay`): on Windows SDR white is in scRGB units (1 = 80 nits); on Wayland white is 203 nits in both encodings and the compositor does the rest; on macOS white is 1 in scRGB, and EDR gives headroom that changes with the screen's brightness.
- **The game's or the player's numbers** replace the display's one by one; 0 follows the display. A peak nobody knows is 1000 nits. A peak below paper white counts as paper white. There are no other limits but the 10000 nits PQ ends at.
- **Calibration.** A display often reports a wrong peak. `ShowHdrCalibration` draws a field as bright as the signal can say, with a square of the set peak in it: where the square cannot be told from the field, the display does not get any brighter.

## 5. Tone curves

`extendCurve` in `post.slang`: below middle gray the SDR curve; above it a straight line with the SDR curve's slope at middle gray, bent by an extended Reinhard shoulder that puts the brightest value of the LUT's axis (58.8 times white) on the peak.

- **ACES**: per channel, before the output matrix. **Reinhard**: on luminance. **AgX**: its curve is one over stops, so the line is straight over stops too, which is a power of the light. **Neutral** (Khronos): its own shoulder starts at 0.76 and is made for any peak, only its end moves. **None**: cut off at the peak.
- With hardly any headroom (below 1.5) the curve blends into the SDR one, so a display that offers 1.05 looks like SDR.
- **The LUT is read between four corners of a tetrahedron in HDR.** Trilinear reading mixes the colors around a gray into it. With Neutral that made waves of up to 3 % in a gray ramp above white. The SDR picture keeps trilinear reading: it has the same waves, smaller, and must not change.

## 6. What was checked

`render_tests --gpu <out> --hdr-only --validation` (lavapipe) and the unit tests:

- PQ against the values of the standards; the numbers of the display and the game put together; nonsense in either.
- Every tonemapper on a gray ramp of 16 stops at headroom 1, 1.05, 2, 5 and 12.5: the SDR picture at 1, the same up to middle gray at all of them, never darker for a brighter input, never above the peak, at least 80 % of the peak reached. The curves are written to `<out>_hdr_curves.csv`.
- The signal in all three formats read back and compared with the nits that went in: less than one step apart.
- Frames with every kind of anti-aliasing; an SDR frame after HDR equal to the one before it; a window in `simulate` with the UI as bright as in SDR; asking for HDR where there is none.
- HDR turned on and off at render scales 0.5, 1 and 1.5, and while frames are generated: the depth has the render resolution and can be copied, and the picture is the one of a view that was HDR from the start.
- The pictures of the other renderer tests from before and after the change: the same bytes.

On a real HDR monitor (2026-12-26, RTX 3070, driver 616.92, 2560x1440, with validation): HDR10, scRGB and off, a changed window size, a borderless window and full screen, FSR and XeSS upscaling and frame generation. The game read white at 140 and the peak at 560 nits by itself. One fault was found and fixed: switching HDR at an unchanged window size left the view with a depth buffer of the window's size that could not be copied. XeSS Frame Generation reported that as Vulkan errors, and a render scale other than 1 drew with a depth of the wrong size. The render itself makes the depth now.

**Not checked:** how HDR looks (it needs eyes, screenshots do not show it), HDR turned on and off in Windows while a game runs, scRGB with frame generation, DLSS Frame Generation, Linux with Wayland, browsers on an HDR monitor.

## 7. Limits

- Vulkan and browsers. A desktop game that runs with WebGPU stays SDR.
- DLSS Frame Generation takes HDR10, not scRGB. FSR and XeSS take both.
- In a browser the canvas' white is the page's white: the UI's brightness and the calibration's picture have no effect there.
- Render textures, thumbnails, screenshots of the AI tools and frames drawn in the background are SDR. The editor's window and its Game view are too.
- X11 has no HDR. Linux needs a Wayland compositor with color management.
- FXAA and SMAA look for edges in the encoded picture: above white they find a little more of them.

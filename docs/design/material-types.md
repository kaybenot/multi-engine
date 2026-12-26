# Material types

Every lit surface was the same one: metal or plastic with a roughness. Skin looked like painted plaster, a leaf with the sun
behind it was black, car paint had one highlight instead of two, velvet did not catch light at its edges, and glass was a
see-through color. Lit materials now have a **type**: standard, skin, leaves, clear coat, cloth or glass. This is part 13 of the
graphics plan; patterns cast by lamps are its second stage: [patterns of lights](light-patterns.md).

## Decision

- **A type is a setting of the shader graph**, compiled into the shader (`ME_SURFACE_TYPE`). The Fragment node shows the inputs
  of the type. A standard material compiles to what it did before and pays nothing for the others.
- **Six graphs come with the engine**: Standard Lit and a sibling per type with the same properties and a few more. A material
  changes its type in the Inspector and keeps its maps and numbers. A game's own graphs choose the type in the graph settings.
- **One type per material.** Each adds one term to the shared lighting code, at three places: the surface, every light, the
  surroundings. Shadows, clusters, area lights, reflection probes, SSR, SSGI and fog work without knowing about types.
- **Types are drawn forward, in both lighting paths, but for leaves.** The deferred path already draws what its G-buffer cannot
  hold with the forward shader. Leaves are different: they are small, many and on top of each other, so lighting each of them
  while it is drawn costs the most, and what they add fits into the G-buffer
  ([deferred rendering](deferred-rendering.md#36-leaves)). Forward and deferred pictures of a scene with every type are the same.
- **Glass reads the picture taken before it.** Rough glass reads its blurred mips. The number of copies per frame is a quality
  setting, with no upper limit in the code.

## Approaches considered

| | Why not |
|---|---|
| One shader with every effect, weights at 0 when unused (OpenPBR, glTF) | every pixel of every material pays for all of them; what a material needs is known when it is made |
| A type id in the G-buffer, all types lit in the deferred pass | the G-buffer has no room for sheen, coat, thickness; a wider one costs every pixel. The deferred shader would branch per type. (Leaves alone fit, with a lighting shader of their own) |
| Skin: blurring the lit picture (separable or Burley profile) | needs diffuse light in a target of its own, a pass per frame and care at edges, with MSAA and in render textures. The best look up close: a possible later quality setting |
| Skin: pre-integrated lookup texture by curvature | curvature has to come from the mesh or derivatives, which show the triangles; one more texture in every pass |
| Leaves: standard lighting on both sides | leaves glow only against the light, and the light through them needs its own color |
| Glass: tracing rays on screen | several times the reads for a picture that still lacks what is off screen; a real refraction belongs to the ray traced path |
| Glass: one copy for all of it | glass behind glass vanishes. It stays the behaviour of the low quality level |

## Design

The code is `shaders/lib/me_surface_types.slang`. `me_lighting.slang` calls it from `meBrdf`, the light loops and `meShadeLit`,
always inside `#if ME_SURFACE_TYPE`.

| Type | What it adds |
|---|---|
| Skin | The cosine of a light loses its corner at the edge of the light: the light fades past it, red farther than green and blue, and is scaled to give back what came. Wide channels use a smoother normal. **Thickness** below 1 lets light from behind through (ears). The shadow is looked up where the light enters, estimated from the curvature of the surface; otherwise the skin's own shadow would cut the soft edge off. Flat surfaces have no soft edge |
| Leaves | Light from the other side, in the leaf's color, strongest when looking towards the light. The shadow is looked up on the lit side. Reflected and passed light together never exceed what came |
| Clear coat | A second GGX highlight (index of refraction 1.5) on the smooth normal of the mesh, with its own reflection of the surroundings. What it reflects does not reach the paint, and the paint under lacquer reflects less than in air |
| Cloth | Sheen: the Charlie distribution with Neubelt's visibility (Estevez and Kulla 2017), and what the fibers take away from the cloth under them. The share is a fitted function instead of a lookup texture: off by 0.013 on average, 0.07 at most |
| Glass | What is behind it, bent by the index of refraction over the glass's thickness, tinted by the base color, absorbed with the distance (Beer-Lambert), blurred by roughness: more, the farther the thing is behind the glass. Something standing in front of the glass is not smeared into it |

### The picture behind glass

`ScreenEffects::recordSceneBehind` copies color and depth and makes blurred mips, with the pass that SSR's history already uses.
`SceneRenderer::glassCopies` decides where in the back to front order the copies go: before the nearest glass objects, at most
`QualityLevel::refractionLayers` of them (Low 1, Medium and High 2, Ultra 4; any number may be set). Glass that gets no copy of its own uses
the last one, so it does not show the transparent things between. The copies cost nothing in a frame without glass in sight.
With 0, in pictures of reflection probes and wherever there is no copy, glass shows the surroundings (probes, sky).

Glass is always transparent, and it does not write depth unless the graph says so. Fog between the camera and the glass is
applied to the light the glass adds, because what is behind it already has its own.

### Files

`"surface": "skin" | "leaves" | "clearCoat" | "cloth" | "glass"` in a `.shadergraph`'s settings; missing means standard, and a
standard graph is written without it, so existing files stay as they are. The Fragment node's new inputs are numbered 8 to 21
in links, the same for every type.

### Import

glTF files say what they are made of: `KHR_materials_transmission`, `ior` and `volume` become glass, `clearcoat` clear coat,
`sheen` cloth. A material that has several becomes the first of these. FBX and OBJ have no common way to say it.

### Tests

`render_tests --gpu <out> --material-types-only` checks light, not looks: in a white room no type gives back more than came; a leaf
is bright against the sun and dark in a shadow; skin is red past the edge of the light and equal to standard far from it; a coat of
0 is the standard surface to the pixel; the forward and deferred paths agree, for leaves with a lamp behind them and with MSAA too; thin glass does not move what is behind it and a ball
does; frosted glass blurs far things more than near ones; glass behind glass needs its copy. It runs on both tiers.

## Limits

- One type per material: no lacquered glass, no skin with sheen.
- Skin spreads light in the shader and not between pixels: small bumps stay a little crisper than in a film render.
- Glass shows only what is on the screen. Like other transparent materials it casts no shadow, not even a colored one.
- The path tracer (and with it baked light) treats every type as standard.
- Simplified copies of plants drawn as pictures (impostors) are not translucent.
- Not imported from glTF: the coat's own normal map, roughness maps of coat and sheen, the thickness map.
- Measured only for correctness on a software renderer. The cost on a graphics card is to be measured: each type against the
  standard one, and the glass copies per layer.

## Stages

1. Types, graphs, editor, import (this note).
2. Lamps with patterns: cookies and IES profiles ([patterns of lights](light-patterns.md)).

# Patterns of lights: cookies and IES profiles

Lamps shine through things: a window's bars, a torch's lens, leaves. And real lamps are not even cones; their makers publish how
bright they are in each direction. Both are one thing here: a texture that a light is multiplied with. Part 13 of the graphics
plan, after the [material types](material-types.md).

## Decision

- Directional, point and spot lights get one field, `cookie`, that takes a texture. An `.ies` file is imported **as a texture**
  (with a mark that it is a light profile), so the same field, picker, replication and streaming serve both.
- All patterns of a view are **layers of the array that holds the maps of [decals](decals.md)**, filled on the GPU. Lights are packed
  with the number of their layer.
- The light's `intensity` stays its brightness. A pattern only takes light away.

### Considered

- *A binding per light.* Clustered lights are read in a loop: a pixel would need any of them. The texture table (bindless) does
  not exist on every device and in no browser.
- *An atlas with a rectangle per light*, like Unity's. Patterns of any size fit, but mips bleed into each other and space has to be
  managed. In a texture array neither happens; its price is one size for all, which is a quality setting.
- *An array of their own*, in half floats and with a repeating sampler. Built first and dropped: with lightmaps, light probes and
  decals a lit shader already reads the 16 textures a browser allows, and every material with a texture would have lost something
  else for it (`me_tier.slang`). The price of sharing: 8 bits a channel (sRGB, so dark gradients keep their steps), values above 1
  are cut, and the size is that of decals.
- *Profiles as a 1D curve per lamp.* Enough for lamps that are the same all around, wrong for street lamps and wall lamps.
- *The profile's own brightness in candela.* Then `intensity` would mean two things. A profile's lumens can be typed in.

## How it works

**Components.** `cookie` on `DirectionalLight`, `PointLight`, `SpotLight`; `cookieSize` (m) on `DirectionalLight`. New fields at the
end, scenes load as before. Package ABI 85.

**Mapping** (`me_lightpatterns.slang`), with the light's own right, up and forward axes:

| Light | Picture | Profile |
|---|---|---|
| Spot | projected over the cone: its edge touches the picture's edges | panorama around the forward axis |
| Point | panorama; its lower edge is the entity's -Y, its middle column the forward direction | the same |
| Directional | plane across the light, repeats every `cookieSize`, middle at the entity's position | none |

The main light's repeating pattern is moved by whole repeats to next to the camera on the CPU in doubles, so it is exact however far
its entity is.

**The array** (`Decals::beginPatterns`). Before a view's lights are packed, the textures they name get a layer, made like a decal's
emission map: scaled to the array's size, sRGB-encoded, with mips. A texture is copied again when it was imported anew, a render
texture for every view. The array grows and gives layers away as for decals (at most 2048 layers, 256 in browsers; a warning after
that). Decals fill at most 12 layers a frame; patterns do not wait, since a lamp would flash without its own.

**Reading.** Lights are shaded in loops without screen derivatives, so the mip comes from the distance to the camera: the pattern's
texel on the surface against a pixel's width there. The sampler is clamped, so patterns that repeat are wrapped in the shader; at the
seam the filter reads half a texel of the edge instead of the other side.

**Where it applies.** `meSampleLight` for clustered lights and `meMainLightPattern` next to the cloud shadows for the main light, so
opaque surfaces in both lighting paths, transparent ones, every material type, volumetric fog and water agree.

**Cost.** Frame data grows by 64 bytes; no texture, sampler or buffer is added. A light without a pattern costs a comparison. A layer
is as large as a decal's map (512²: 1.4 MB).

### `.ies` files

`LightProfile` reads LM-63 files of 1986 to 2019: any line breaks, `TILT=NONE`, `INCLUDE` (skipped) or a file name (not opened), photometry
type C. A quarter or a half that was measured is mirrored, one plane goes all around, and directions beyond the measured angles are
dark. The result is a panorama of 256 x 256 (1 x 256 for one plane), 1 in the brightest direction, packed as shared-exponent floats
(`TextureData::lightProfile`, a flag in the `.tex` file).

## Tests

`texture_tests`: profiles of one plane, four, quarters and halves, broken files, the way through a `.tex` file.
`render_tests --gpu <out> --light-patterns-only`: a picture of four colors shows each in its corner, also when the lamp is rolled; the
forward and deferred paths agree; a missing texture is the plain lamp to the pixel; profiles end at their angle for
spot and point lights and point to the right side; stripes of the main and a second directional light, also with the entity 1000 km
away; 25 patterns at once; the beam in fog has the picture's colors. It runs on both tiers.

## Limits

- Area lights have no pattern.
- The path tracer, and with it baked light, does not see patterns. A *Mixed* light still draws its direct light with one.
- The bounced light of screen-space GI has the pattern, since it starts from the picture.
- Photometry of types A and B (headlights, floodlights) is refused with a message.
- A picture over a spot light's cone needs an outer angle below about 89°.
- On WebGPU, materials that bring so many textures that decals give way (`me_tier.slang`: 4 and more on opaque surfaces with light
  records) are lit without patterns too, and so is everything in the deferred path, whose lighting pass reads 5 textures of its own.
- Not measured on a graphics card yet.

# Maps in materials

> The ORM map's alpha may hold a height: [layered surfaces](layered-surfaces.md) blend by it. Standard Lit ignores it.

Standard Lit, the material of imported models, had a color and a normal map; metallic and smoothness were one number for the
whole surface, and occlusion and emission maps did not exist. The model import dropped what files say about them, and a model
without a color texture got no materials at all. Now a model with a full set of maps looks right without anyone touching it.
This is part 1 of the graphics plan; baking and ray tracing read the same maps and vertices later.

## Decision

- **One packed map.** Occlusion, roughness and metallic are one texture: red, green, blue, linear, as in glTF (`_OrmMap`).
  Separate files are packed at import. One texture to load, keep and sample instead of three.
- **Numbers multiply maps**, as in glTF: metallic = blue x `_Metallic`; roughness = green x (1 - `_Smoothness`); occlusion =
  lerp(1, red, `_OcclusionStrength`); emission = `_EmissionMap` x `_EmissionColor`. The maps default to white, so a material
  without them is lit exactly as before.
- **Tangents in the vertices**, 4 bytes each: the file's own, or made like MikkTSpace with meshoptimizer
  (`meshopt_generateTangents`), which the engine already uses for [simplified copies](mesh-lod.md). Normal maps are baked against
  these tangents; any others bend the light where the texture is stretched or turned.
- **The import connects everything**, first from what the file says, then from the names of the textures beside the color map.
- **What people edited is theirs.** Only a graph or a `.mat` that is still exactly what an earlier engine wrote is replaced.

## Approaches considered

| | Why not |
|---|---|
| Three textures (occlusion, roughness, metallic) | three times the memory and reads, three of the 16 textures a material may have |
| Metallic and smoothness in red and alpha (Unity) | needs a format with alpha, no place for occlusion, and glTF files would be repacked |
| Tangents only from derivatives in the pixel shader (as before) | no memory, but constant per triangle: facets on smooth models, and not what the baker used. Kept for meshes without tangents |
| Tangents as four floats | 16 bytes; the error of 8 bits (under half a degree) is below that of an 8 bit normal map |
| A quaternion for normal and tangent (QTangents) | 8 bytes instead of 16 for both, but touches every shader and package that reads normals: its own change |
| The mikktspace library | one more dependency; meshoptimizer's result is compatible |

## Design

### Vertices

`MeshVertex::tangent` is the last field (40 bytes in all): RGBA8 snorm, the direction U grows in and in the last byte which side
the bitangent is on. `cross(normal, tangent) * side` points to the top of the image, which is where a normal map's green points
(OpenGL, glTF). 0 means none: the shader works a frame out from derivatives. `.mesh` files are version 5; older ones load without
tangents, and the editor imports their models once more.

`buildMeshTangents` (`me/assets/MeshLods.h`) fills in the missing ones and splits the vertices where a mirrored
texture meets itself. It runs before the simplified copies, which use the same vertices. Skinning, cloth and models bent along a
spline carry the tangents along; an entity mirrored by a negative scale is handled in the vertex shader.

The pixel shader follows MikkTSpace: tangent and bitangent are interpolated and not normalized again.

**A bug found on the way.** The frame from derivatives had its tangent the wrong way round (screen Y goes down in Vulkan), so
bumps were lit from the opposite side along U. `testMaterialMaps` holds a normal-mapped square against one that really is turned,
for every way the texture can lie on it, and fails with the old function.

### Import

| Source | Metallic | Roughness | Occlusion | Emission |
|---|---|---|---|---|
| glTF | blue of metallicRoughness | green of metallicRoughness | red of occlusion | emissive x factor x `KHR_materials_emissive_strength` |
| FBX, OBJ, ... | its metalness map | its roughness or shininess map (Blender writes roughness there: the name decides) | its occlusion map | its emissive map |
| Names next to the color map | `_Metallic`, `_Metalness` | `_Roughness`, or `_Smoothness` / `_Gloss` inverted | `_AO`, `_Occlusion` | `_Emission` |
| Packed by name | `_ORM`, `_ARM`: blue; `_MetallicSmoothness`: red | green; alpha inverted | red | |

A texture whose channels already are where the shader reads them is used as it is. Otherwise `writeOrmMap` packs one as large as
the largest source. Formats other than glTF have no rule for a map and a number together and exporters leave any number there, so
with a map the number becomes neutral (metallic 1, smoothness 0).

Names are read by `parseTextureName` (`me/editor/TextureNames.h`): words split at capitals and separators, sizes and formats
(`4K-JPG`) skipped. Words that mean other things too ("Scratched metal.png") are only believed when the rest of the name matches
another texture. The texture importer uses the same function to pick the kind (color, normal map, data) of a new texture.

A model gets materials when any map exists, or when a glTF material glows. Others keep their colors in the vertices as before.

### Editor

The material inspector sets the neutral numbers when a map is chosen (`setValuesForMaps`) and packs separate maps (**Pack
maps...**). For AI assistants: `material_create` does the same, `texture_pack_orm` packs, `model_import` returns the maps it found.

## Limits

- Models have one set of texture coordinates: a map that uses the second is left out, with a warning.
- Occlusion darkens the surrounding light only, not the sun and lamps.
- glTF's specular, clearcoat, sheen and transmission are not read (material types are another part of the plan).
- 4 more bytes per vertex: 11% more memory for vertices. The frame time on a graphics card has not been measured.

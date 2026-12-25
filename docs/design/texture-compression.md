# Compressed and HDR textures

Imported textures used to be 32 bits per texel, always, and an `.hdr` panorama was cut to 8 bits: a sun was no brighter than
a white wall. Now textures are stored in the blocks the graphics card samples directly, a quarter of the memory or less,
and HDR pictures keep their brightness. Lightmaps and reflection probes will use the same files and the same compressor.

## Decision

| Picture | Format | Bytes per texel | Uncompressed |
|---|---|---|---|
| color, data (masks, roughness) | BC7 | 1 | 4 |
| the same with the *Low* setting, without transparency | BC1 | 0.5 | 4 |
| normal map | BC5 (x and y; shaders calculate z, as they did) | 1 | 4 |
| HDR (`.hdr`, later lightmaps and probes) | BC6H | 1 | 4 (RGB9E5) or 8 (RGBA16F) |

- **Compressed at import, by default.** Each texture has a *Compression* setting: None, Low, Standard, High. Nothing has to be
  set for a texture to be small, and nothing stops a game from keeping one exact.
- **Compressors made for these formats, on the CPU, on every core.** BC7 is bc7e (the scalar version of Basis Universal), BC1
  and BC5 are rgbcx, BC6H is our own (`packages/me.rendering/editor/Bc6h.cpp`). They are in the editor only.
- **Devices without the formats get plain texels.** Every desktop graphics card samples BC; phones mostly do not. There the
  blocks are unpacked while the texture loads, on the loading thread, into what the engine used before (RGBA8), or RGB9E5 for
  HDR. A game ships one set of files.
- **One file for flat pictures, layers and cubes**, so that baked light needs no format of its own.

## Approaches considered

| | Why not |
|---|---|
| Basis Universal / KTX2 supercompressed textures, turned into the device's format while loading | one file for desktop and phones, but a transcoding step at every load and lower quality than BC7 made for the picture |
| Compressing on the graphics card (compute) | fast, but another result on every card and driver, and the import runs on machines without one (CI, servers) |
| BC3 for color with alpha, BC1 for the rest (what engines did for years) | the size of BC7 or half of it, with visible blocks in gradients. BC1 stays as a choice, BC3 has no use left |
| ASTC files for phones next to BC | the right next step when phones matter: twice the import time and files today |
| RGBM / RGBE in RGBA8 for HDR | 4 times the memory of BC6H, and filtering and mips are wrong |

## How it works

`me/assets/Texture.h` has `TextureData`: a size, layers (6 for a cube), a format, sRGB or not, and mips. A `.tex` file is that,
version 2: `MTEX`, version, width, height, layers, flags (1 sRGB, 2 cube), format, number of mips, then the texels of each
mip, layer after layer. Files of version 1 still load; the editor imports their pictures once more.

The importer (`me.shadergraph`) decodes the picture (HDR into half floats), makes the mips, lets the smaller mips of a normal
map have length 1 again, and compresses. Pictures with a side below 4 texels (gradients, single colors) stay uncompressed.
Values above 65504, the largest half float, are cut to it.

`setBlockSupport` holds what the renderer's device can sample; `readTextureForDevice` and the `AssetManager` unpack the rest.
WebGPU only has compressed textures whose sides are multiples of 4: other pictures are unpacked there.
`render::createTexture` (`me/render/TextureUpload.h`) makes the GPU texture, also of layers and cubes, and unpacks as a last
resort when a texture reached it another way.

Code that looks at texels on the CPU (thumbnails, terrain layers, brush masks) asks `texturePixels`, which gives RGBA8
whatever the format.

### The BC6H encoder

A block is one or two lines through color space with 16 or 8 places on them; the 14 modes of the format divide the 128 bits
differently between the ends of the lines. For each block:

1. A line along the axis on which its 16 texels vary most.
2. The most precise mode that can hold the ends, refitted once by least squares.
3. Where one line leaves an error, the 32 partitions are ranked by what the two best lines would leave, and the best few are
   tried (more with *High*).

The error is measured on the bits of the half floats, which grow with the logarithm of the value: a dark corner of a panorama
counts as much as the sun in it.

### Panoramas and ambient light

The sky's cube has 128 texels per side, and a panorama has 2000 to 8000 around: reading one texel for each would miss a
small sun or hit it by chance, which did not matter as long as nothing was brighter than 1. The faces and the prefiltered reflections now read
the mip of the panorama that covers their solid angle, and the ambient light averages every texel of the cube.
The cube holds up to 60 million nits; the sun of an unclipped panorama is brighter and is cut there. A
Directional Light is still what gives a scene its sun and its shadows.

## Measured

Speed is per thread of the build machine (a virtual one, 4 cores, other work running), quality is the average PSNR of a set of
test pictures; higher is better, 3 dB is half the error.

| BC7 encoder | dB | megapixels / s |
|---|---|---|
| bc7e ultrafast | 46.2 | 13.7 |
| **bc7e veryfast (Standard)** | **49.7** | **1.3** |
| **bc7e basic (High)** | **50.7** | **0.37** |
| bc7enc, uber 0 / 4 | 48.6 / 48.9 | 2.9 / 1.2 |

BC1 (rgbcx) at level 10, *Low*, reaches 36.5 dB at 4.6 megapixels / s.

BC6H on all 4 cores: 1.6 to 1.9 megapixels / s (*High*: 1.0), 0.04 to 0.08 stops of error on panoramas, and the
mean brightness stays within 0.3 %.

`texture_tests` checks quality, files and the fallback; `render_tests --textures-only` draws every format next to the
uncompressed picture and compares the light of a sky with a small sun with the calculated one.

## For the parts to come

- **Lightmaps**: `TextureData` with `layers` and `TextureFormat::RGBA16F`, then `compressTexture(t, BC6H)`, `writeTexture`,
  `render::createTexture`. Link the editor library with `me_texture_compression`.
- **Reflection probes**: the same with `cube = true` and 6 layers, in the order +X, -X, +Y, -Y, +Z, -Z.
- BC6H has no alpha and no negative values: directional data needs an offset or a BC7 texture next to it.
- Not done: ASTC for phones, blocks chosen to pack well in content packages (RDO), compressed terrain layers (they are mixed
  from three textures when the terrain loads and stay RGBA8).

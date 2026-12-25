# Decals

A decal is a picture thrown onto the surfaces it meets: dirt in a corner, a crack in a wall, blood, a road marking, a footprint. It needs no mesh of its own, follows steps and bumps, and is lit like the surface it lies on. Walls, models, terrain and glass all get it.

There are two kinds:

| | [Decal](api:Decal) entities | [Decals.Place](api:Decals) |
|---|---|---|
| For | what belongs to the level: dirt, signs, cracks | marks the game leaves: bullet holes, blood, footprints |
| Made | in the editor, or by server code | by one line of code |
| Lives | until it is deleted | for a time you give, or until newer ones take its place |
| Players who join later | see it | do not get it |

## Putting decals into a scene

1. Make a material from **Standard Lit** whose *Base Map* is the picture. What is transparent in the image is not drawn, so a PNG with an alpha channel gives the shape.
2. In the Scene view's tools pick **Decal**, choose the material and a size in the panel at the top right.
3. Click a wall, the ground or a model. The outline shows where the decal will lie; the arrow points into the surface. **Ctrl + mouse wheel** turns it, *Random turn* lays each one another way.

**Entity → Decal** puts one on the ground in front of the camera. A decal is an ordinary entity: move it, scale it, copy it, put it into a prefab.

In the inspector:

| Field | |
|---|---|
| *Size* | width and height of the picture, and how deep the box reaches. Everything in the box gets the picture, so keep it as shallow as the surface allows |
| *Color*, *Opacity*, *Emission* | on top of the material's, so that one material serves many decals |
| *Affects Color / Normal / Smoothness* | what of the surface it changes. *Smoothness* alone is a wet spot; *Normal* alone is a dent |
| *Max Angle* | surfaces steeper than this get nothing: a stain on the floor does not run down the side of a step |
| *Depth Fade* | fades out towards the front and back of the box |
| *Priority* | which one lies on top where decals overlap |
| *Layers* | only objects on these [rendering layers](package:me.rendering) get it. Put characters on a layer of their own and take it away here, and nobody walks through a floor marking with it on their shoes |

## The material

Decals use the maps and values of **Standard Lit**: base map and color, normal map and its strength, the ORM map's roughness and metal, smoothness, metallic, and emission. A shader graph of your own works as far as its properties have the same names (`_BaseMap`, `_BaseColor`, `_NormalMap`, `_OrmMap`, ...); its nodes do not run, so animated or procedural effects do not show. The occlusion in an ORM map is ignored, and so is tiling: a decal shows its picture once.

A decal without a material, or with a broken one, is magenta.

## Marks from code

```csharp
using MultiEngine;

namespace MyGame;

/// <summary>What shots leave behind.</summary>
[Component("MyGame.ShotEffects")]
public partial struct ShotEffects : IComponent
{
    /// <summary>The mark on a wall.</summary>
    [AssetType(AssetKind.Material)] public AssetRef BulletHole;
}

/// <summary>The server calls this for every hit: players nearby see the mark.</summary>
public static class ShotMarks
{
    /// <summary>Leaves a hole that moves with what was hit.</summary>
    public static void Leave(in ShotEffects fx, in RaycastHit hit) =>
        Decals.Place(fx.BulletHole, hit.Point, hit.Normal, size: 0.12f, attachTo: hit.Entity);
}
```

- On a **client** the decal appears on that client only: right for footprints and everything a client can work out itself.
- On the **server** it is sent to the players within `range` meters (80 by default).
- `rotation` is random unless you give one, so repeated marks do not look alike.
- `attachTo` makes it move with an entity (a door, a lift) and go when the entity goes. It does not bend with the bones of an animated character.
- `lifetime` and `fadeOut` let it dry up. `Decals.Clear()` removes all of them, for a new round.

For everything else (color, layers, what it changes) pass a whole `Decal`: `Decals.Place(new Decal { Material = blood, Size = new Vector3(1.5f, 1.5f, 0.6f), Layers = 1 }, hit.Point, hit.Normal, lifetime: 60)`.

## How many

None of these is a wall: set what your game needs.

| Setting | Default | |
|---|---|---|
| Project Settings → Rendering → **Placed decals** | 1024 | marks from code that a world keeps; beyond it the oldest fade out. 0: no limit |
| Quality → **Decals** | 512 (Low 128, Medium 256, Ultra 2048) | decals in one view, the nearest ones |
| Quality → **Decal resolution** | 512 (Low 256, Ultra 1024) | pixels along a side of each picture. A material takes one picture per kind of map it uses: 1.3 MB each at 512 |
| *Draw Distance* of a decal | 100 m | it fades out before; 0: always shown |

The cost is in the pixels: a pixel pays for every decal whose box it is in, covered or not. Hundreds spread over a level are cheap; twenty large ones on top of each other are not. Many decals of one material share its pictures.

## Common problems

| What you see | What to do |
|---|---|
| Nothing | The box does not reach the surface, or the arrow points away from it. Check *Layers* and *Max Angle* |
| It is stretched on one side | The surface is steep: turn the decal towards it, or lower *Max Angle* |
| It shows on the other side of a thin wall | Make the box less deep than the wall |
| It is blurred up close | A higher *Decal resolution*, or a smaller decal |
| Not on grass, water, particles or an unlit material | They do not take decals |
| Not on distant trees | Far away these are flat pictures (impostors), which have none |

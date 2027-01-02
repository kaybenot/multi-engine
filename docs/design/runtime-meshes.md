# Meshes and collision shapes from game code

Game code makes a mesh while the game runs (a road, a cave, a piece of ground) and shows it, collides with it and removes it again, without a
file. C#: `RuntimeMeshes` and `MeshData` in `me.rendering`. Status: **implemented 2026-12-25**.

## What was missing

A game that generates its world had one way to get a mesh into the engine: write `Library/Imported/<id>.mesh` and `.col` itself and use the id. One such game wrote
401 files (44 MB) in 150 seconds of driving. On one computer, its server and its client wrote the same files at the same time, and in 4 of 32
runs one of them read half a file or could not open it. C++ had `addRuntimeMesh()` (rails bent along a spline), but no
collision, an id that differs in every process, and no way to C#.

## Decision

- **A mesh has a name, and its id follows from the name.** `RuntimeMeshes.IdOf("road/12")` is the same number in every process. A component that
  names the mesh replicates like any other, and nothing has to be agreed on first. The id is an ordinary asset id
  (`0x4D4552` and 40 bits of a hash), so it fits `Model.Mesh`, `Collider.Mesh`, `Foliage.Mesh` and whatever a package adds.
- **The mesh does not go over the network.** Both sides make it from the same few numbers (a seed, a place), as with
  [generated terrain](terrain-runtime.md). The server needs it to collide, the client to draw it and to predict its player.
- **It is a file in memory.** The content is what an importer would have written, and `AssetDatabase::importedPath()` of such an id is a path that
  `me::vfs` answers from memory. Every consumer therefore works without code of its own: the renderer, collision meshes and convex
  hulls, cloth, acoustic geometry, navigation, UI pictures. They load it as they load files, on background jobs where they do so for files.
- **A mesh belongs to the worlds that made it.** A server and a client in one process (play mode, a co-op host) share the one of the same name.
  It is gone when every world has removed it or stopped. A game cannot leak meshes from one session into the next.
- **Replacing is making it again.** What shows the mesh and what collides with it follows. The same data again changes nothing, so a
  hot reload, or the second world that makes it, costs a comparison.

## Approaches considered

| | Why not |
|---|---|
| Keep writing files, but safely (write to a temporary file, rename) | Still disk work for data that is needed once, a folder that grows, and nobody who knows when to delete |
| A handle from `Create()` instead of a name | Different on the server and the clients: a game would have to send a table of handles, and wait for it |
| A component with the vertices | Replicates megabytes that the client can make itself; components are plain data of a fixed size |
| Give renderer and physics the arrays directly (`AssetManager::put`) | Every consumer needs its own call and its own type, in packages that do not know each other. `put` stays right for one type in one place |
| Send meshes from the server | The amount of data; a game that needs it can send what the mesh is made from |

## How it works

`me::RuntimeMeshes` (core, `me/assets/RuntimeMeshes.h`) holds the bytes, the owners and a revision of each part (drawn, collision). Revisions never
repeat, also when a mesh is removed and made again.

`setRuntimeMesh()` (`me/assets/Mesh.h`) checks a mesh and turns it into the two files: no triangles, an index without a vertex, a position that is not
a number are errors with a text, which C# throws as an `ArgumentException`. Two names with the same id are an error too (names are mixed well, so about one chance in
two million with a thousand names); the text says which.

When the content changes:

1. the new bytes are in place, then `AssetManager::forget(id)` drops everything loaded from the old ones (or being loaded), whatever its type;
2. a counter for all meshes grows. Who keeps something made from a mesh compares the counter, and then the revision:

| | On a change |
|---|---|
| Renderer (`GpuResources`) | loads the new mesh and puts it under the same handle; the old one is drawn until then. A removed mesh is freed half a second later (a mesh that is removed and made again in the same moment does not flicker) |
| Physics (`ColliderShapes`) | the revision is part of the key that says whether a body's shape changed: the shape of the living body is swapped |
| Navigation, acoustics | the revision is part of the stamp of what they read |

**A mesh that is not there yet** is no mistake: a client may see the entity before its own code has made the mesh. It is not drawn, and a collider has
no body, instead of the cube and the 1 m box that stand in for a missing file.

`addRuntimeMesh()` stays for meshes that one process draws and nobody else needs to know (`me.splines`); the renderer now notices by itself when
one is removed.

## The rule for names

Say in the name everything the mesh is made from: `ground/{seed}/{x}/{z}`. One name then always means one mesh, and it does not matter which side is
ahead. Replacing the content under one name is for changes that every side makes at its own time (a client's preview, an editor tool); in a
server and a client that share a process, the newest content counts for both.

## Simplified copies

`MeshData.Simplify` (on by default) gives the mesh simplified copies for the distance, like an imported model
([mesh LOD](mesh-lod.md)). The bytes in memory only say that they are wanted; `readMesh()` makes them, on the job that loads the
mesh for drawing. Open edges stay as they are, so pieces next to each other show no gap. Why it is done there:
[plants without a terrain](vegetation-without-terrain.md#meshes-made-in-code).

## Costs

Making a mesh is a copy and a check: 0.3 ms for 20,000 triangles on the build machine (a cloud CPU). The collision shape is built when a body first needs it, as for an
imported mesh. The bytes stay in memory while the mesh exists, because a consumer may ask later; a mesh for drawing only (`MeshUse.Draw`) has no
collision bytes and the other way round.

## Not in it

- Skinned meshes.
- Reading a mesh back from C#.

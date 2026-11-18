# Navigation

Navigation meshes and agents that walk on them. A mesh is made from the level's geometry (baked in the editor), the server loads it for every map and shares it between the map's instances, and agents (NPCs) walk on it to destinations game code gives them.

## Baking

Window → Tools → **Navigation** → **Bake**. The mesh is made from:

| Source | Notes |
|---|---|
| **Static** entities with a `Collider` | boxes, spheres, capsules and meshes (`Mesh`, `.col` files); only the collision layers ticked in the bake settings; no triggers, moving bodies or characters. Boxes, spheres and capsules are solid (the ground inside them is not walkable); meshes are surfaces — cut the inside of a closed building made of a mesh with a `NavModifier` of area NotWalkable |
| terrains (`Terrain`) | their collision height field (`.hcol`, saved with the terrain) |
| `NavModifier` | a volume (box / cylinder): the mesh inside gets an area or is cut out |
| `NavLink` | a connection the mesh does not have by itself (a jump, a ladder, a gap) |
| `WaterSurface` | the ground under deep water is not walkable; agent types that swim walk on the surface (area Water) |

Baking runs in the background and incrementally: the mesh is made of tiles (32 × 32 m by default) and a tile is built again only when the geometry around it or the settings changed. **Auto-bake** does it by itself a moment after the scene changes. The scene view shows the mesh in the colors of its areas (Gizmos → Show navigation mesh) and tiles out of date (orange frames).

The files are next to the map's file: `Assets/Maps/<Map>.navmesh/` (a map without a `.map` file: next to its first scene), so they go to git and into game builds. Streaming maps keep their tiles in files per map cell.

## Settings (Project Settings → Navigation)

* **Agent types**: name, radius, height, highest step, steepest slope, swimming. Every type has its own mesh. The default "Humanoid" has the size of the default `CharacterController`.
* **Areas** (up to 32): cost (how much walking a meter of it counts), color. Built in: Walkable, NotWalkable, Water, Jump.
* **Bake**: voxel and tile size, precision, collision layers.
* **Run time**: the path finding budget per tick (A* nodes of all of an instance's requests together), searches at once, the size of one search, shared target (from how many agents going to one place a flow field is made) and the field's radius, long path distance, the mesh on clients.

The server loads a map's mesh when it creates an instance. Every instance of the same map in a process shares one copy (read only).

## Open worlds

* **Long paths** (farther than "Long path distance", 200 m by default): planned over the graph of tiles first (saved by the bake, `<agent>.navgraph`), then searched exactly only a few tiles ahead — the next stretches on the way. It is paid from the same budget per tick as other searches, and one search's memory does not grow with the length of the way. An agent sent a few kilometers away starts walking after a few ticks (the plan is computed a slice at a time).
* **Shared target**: when many agents (the "Shared target" setting) wait in the queue for the same place, their paths come from one flow field (one search from the target, within the field's radius) instead of a search each — a crowd running to one point does not clog the queue.
* **Streaming maps**: the mesh is saved in files per map cell. The server loads all of it. A client with "Navigation mesh on clients" keeps only the tiles of the cells around the camera (the Full ring of cell streaming) — client queries beyond that ring find nothing.

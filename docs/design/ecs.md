# Entity storage (ECS): sparse array, component handles, views

Design document and measurements for stage 7 of the plan from the architecture audit (November 2026). Code: `core/include/me/world/World.h`, `ComponentRegistry.h`; benchmark: `tests/ecs_bench.cpp`; tests: `world storage` in `tests/engine_tests.cpp`.

## 1. What was wrong

| Problem | Effect |
|---|---|
| The component pool index (`entity → slot in the pool`) and the entity table were `std::unordered_map`. | Every `get()`, `alive()`, `owner()` was a hash and a jump through memory. |
| `registry.id<T>()` looked up a map by `std::type_index`. | `world.get<T>(e)` cost about 55 ns, of which `get` itself was 14 ns. |
| `find(name)` / `idOf(name)` built a `std::string` for the lookup. | An allocation in each of the ~114 calls of `idOf("…")` in runtime code, many of them every frame. |
| C++ had no query over several components (C# has `World.Query<A, B>`). | Code joined pools by hand: `forEachWith(A)` + `get(B)`. |

## 2. What changed

**A paged sparse array** (`detail::SparsePages`). An entity id is an index: a page holds 1024 ids, pages exist only where there are entities, and a page whose last entity is gone is freed (ids are not reused, so it will not be needed again). The two id ranges (server ids from 1, client-local ids from `kFirstLocalEntity`) have separate page tables. `find()` is two array reads, with no hashing and no allocation.

- Component pool: a dense array of data and entities as before, and the `entity → slot` index is a `SparsePages<uint32_t>`.
- Entity table: the records stay in the map (its order is the order of `forEachEntity`, which stayed unchanged because existing code depends on it), and a `SparsePages<EntityRecord*>` finds a record without hashing (`alive`, `owner`, `componentsOf`, `add`, `destroy`).
- `World` can no longer be copied (nobody did that).

**Component id by C++ type.** `registry.id<T>()` asks once per type and library for a small type number (`detail::nativeTypeSlot`, shared across the process), then reads an array. Lookup by name uses `std::string_view` without creating a `std::string`.

**`ComponentHandle<T>`**: a component type resolved once (by C++ type or by name, also for C# components). `World::get(handle, e)`, `add`, `has`, `remove` no longer look the type up.

**`World::view(a, b, …)`**: the entities that have all the given components, together with their data. It walks the smallest of the pools and checks the others (array reads):

```cpp
const ComponentHandle<Transform> transform(registry);   // once, not every frame
const ComponentHandle<Velocity> velocity(registry);
world.view(transform, velocity).each([&](EntityId e, Transform& t, Velocity& v) { t.position += v.value * dt; });
```

While iterating, you must not add or remove these components or destroy entities (the same as with `forEachWith`).

`kPackageAbiVersion` went up to 11 (the layout of `World` and `ComponentRegistry` changed): native packages built earlier must be rebuilt.

## 3. Measurements

`build/Release/bin/ecs_bench` (Release, MSVC, the same machine, best of 7 runs). 100,000 entities: each has `Position`, half have `Velocity`, every tenth has `Health`.

| Operation | Before | After |
|---|---|---|
| `get(id, entity)`, random order | 14.2 ns | 5.9 ns |
| `get(id, entity)`, creation order | 7.8 ns | 2.2 ns |
| `get<T>(entity)`, random order | 54.7 ns | 8.3 ns |
| `get(handle, entity)`, random order | – | 5.9 ns |
| `get(id, entity)`, 90% misses | 11.3 ns | 3.7 ns |
| `alive(entity)`, random order | 8.4 ns | 2.1 ns |
| `forEachWith(Position)` (per entity) | 0.63 ns | 0.64 ns |
| `forEachWith(Velocity)` + `get(Position)` (per entity) | 10.1 ns | 2.5 ns |
| `view(Position, Velocity).each` (per entity) | – | 2.8 ns |
| `view(Position, Velocity, Health).each` (per entity, 10,000 hits) | – | 5.1 ns |
| add + remove a component (alternating) | 60.7 ns | 19.0 ns |
| create an entity with 2 components / destroy (alternating) | 420 ns | 194 ns |
| memory (`approximateBytes`) | 14.6 MB | 12.9 MB |

Notes on the numbers:

- The result of `get(id, entity)` in random order depends on how the compiler lays out the benchmark loop: successive builds of the same code gave 3.4 to 5.9 ns. The table gives the last build's result; the order of magnitude of the gain (2.4–4×) is stable.
- Iterating one pool (`forEachWith`) does not use the index, so it did not change.
- `view` over two components costs as much as a hand-written `forEachWith` + `get`; it gives more readable code and picks the smaller pool, not extra speed.

## 4. Limits of the solution

- A page table grows up to the highest id in its range that still has a live entity with the given component (8 bytes per 1024 ids). A server that creates entities for many days and never destroys old ones with low ids therefore keeps page tables proportional to the number of ids issued (about 8 kB per million ids and pool). Trailing empty entries are trimmed.
- An entity with a very high id given by hand (`createWithId`) costs the whole page table up to that point. The engine issues ids sequentially, so in practice this does not happen.
- Runtime code still calls `idOf("name")` in about 114 places; it is now a lookup without allocation, but switching to `ComponentHandle` on hot paths (`WorldView.cpp`, `AnimationSystem.cpp`) was not done. (Done later: [architecture-audit.md](architecture-audit.md), 5.1.)

# Troubleshooting and Limitations

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

This file states exactly what the shipped build **does** and **does not** do — read the
**Limitations** section before planning a feature around the plugin.

---

## 1. Troubleshooting

### "Nothing appears in the level"

| Cause | Fix |
|---|---|
| No pawn in the world | Streaming is anchored on `GetFirstPlayerController() → GetPawnOrSpectator()`. Add a **PlayerStart** and a possessed pawn (the Game Mode must have a default pawn). |
| `TerrainMaterial` not set | The proxy falls back to `UMaterial::GetDefaultMaterial(MD_Surface)`: the geometry exists but looks flat. Assign a material. |
| You tried to place `BP_VoxelTerrainComponent` in the level | A component is not an actor — it cannot be dragged into a level and never appears in **Place Actors**. Place `BP_VoxelTerrain` (the demo Actor), or add `BP_VoxelTerrainComponent` to one of your own actors. |
| The component was added to an actor that never runs `BeginPlay` | `StreamTick`, both pools and the noise loading start in `BeginPlay()`. The component must live on an actor registered in a running world (not in a Blueprint preview). |
| `LogVoxelTerrain: Error/Warning` about textures in the log | See "Noise textures behave differently in a packaged build" below. |
| The camera is far from the area you expected around the origin | Streaming follows the pawn; chunks only exist within `LOD0RadiusChunksXY/Z`. Move the pawn or increase the radii. |

### "The terrain is offset from where I dig / edits land in the wrong place"

* The terrain actor has to stay at **Location (0, 0, 0), Rotation (0, 0, 0), Scale (1, 1, 1)**. Chunk
  and voxel coordinates are absolute world coordinates, but the baked world-space vertices are still
  multiplied by the component's `LocalToWorld`, and the collision proxies inherit it
  (`SetupAttachment(this)`). Moving `BP_VoxelTerrain` therefore displaces the geometry relative to the
  chunk grid, so `ApplyEdit` writes into the wrong chunks and `CalcBounds()` no longer matches what is
  drawn. See `Getting_Started_en.md` §4 ("Position: the terrain actor must stay at the world origin").
* To move the playable area, move the **PlayerStart / pawn spawn** instead — chunk coordinates may be
  negative, so the grid already covers the area around any spawn point.

### "Terrain appears slowly / holes remain after teleporting"

The request budget per streaming tick is fixed (8, 16 or 24 depending on the pawn's speed). After a
long teleport the closest chunks fill in first. Keep `LOD0RadiusChunksXY/Z` only
as large as you need, and use `UnloadDelay` (2…5 s) to stop load/unload thrash when a player hovers
near a chunk boundary.

### "I fall through the terrain I just dug / there is no collision at all"

* `bGenerateCollision` must be `true` (it is by default).
* Collision only exists inside the `CollisionRadius` box (in chunks) around the pawn; chunks outside
  that box are visual only. Increase `CollisionRadius` (about (2,2,2) is the practical maximum).
* The pool pre-warms 256 components; if a scene needs more simultaneous collidable chunks, call
  `PrewarmCollisionPool(N)` yourself (C++) or reduce `CollisionRadius`.
* Collision is cooked as **complex** (`bUseComplexAsSimpleCollision = true`), so it matches the dug
  surface exactly but costs more than convex primitives.

### "Clicking the terrain does nothing"

* An `AVoxelInteractionActor` must exist (or you must call `ApplyEdit` yourself).
* The trace only edits the `UVoxelTerrainComponent` of the **hit actor**. If collision is off, the
  trace hits nothing → no edit. If something else is hit first (a wall, a large trigger volume
  blocking `ECC_Visibility`), that actor is the one being checked.
* The edit point is pushed `max(EditRadius·0.5, 50)` cm in front of the hit point; if you call
  `ApplyEdit` yourself with a point exactly on the surface, push it slightly inwards, otherwise the
  SDF smoothing band may only produce a very shallow change.

### "Noise textures behave differently in a packaged build"

In a packaged build the plugin reads the **cooked** mip 0, which must be CPU-readable:

1. Set the texture's **Compression Settings** to `TC_Grayscale` or `TC_UNORM` (BC-compressed formats
   are skipped with a `LogVoxelTerrain` warning).
2. Keep the **noise layers** **square** (2D) or **cubic** (volume) with **at least 4 per side** —
   smaller layers are silently skipped. The biome map only has to be square (no 4-pixel minimum).
3. sRGB on or off is fine; the plugin linearises when the asset is flagged sRGB, so editor and
   packaged results agree.

### "Materials missing / pink in a packaged build"

The terrain is rendered by a custom scene proxy, so materials are reported through
`GetUsedMaterials()` (implemented) and `EnsureIsComplete()` in `BeginPlay`. If you replace
`TerrainMaterial` at runtime, call `ReregisterComponent()` so a new proxy is created. Keep the
material inside the plugin content (or another cooked asset) so the Cooker sees it.

### "Compile errors after copying the plugin"

* The plugin folder must be named `VoxelTerrain` (the module name and `VOXELTERRAIN_API` derive from
  it).
* C++ project: add `"VoxelTerrain"` to `PublicDependencyModuleNames`, then regenerate project files.
* If `Source/ThirdParty/Transvoxel/Transvoxel.h` is not found, `VoxelTerrain.Build.cs` must keep

  ```csharp
  PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "..", "ThirdParty", "Transvoxel"));
  ```

---

## 2. Known limitations (accurate as of the shipped UE 5.8 build)

### 2.1 LOD — per-chunk LOD data structures exist, no seamless stitching

* `FChunkKey` carries `LOD`, `UVoxelGenerator::GenerateChunk` scales the sampling stride by `2^LOD`
  and the chunk world offset by `2^LOD` — but `FTransvoxelMesher::GenerateRegular` meshes cells at
  `VoxelConfig::VoxelSize` regardless of `LOD`, and `StreamTick` only ever requests `LOD = 0`.
* Only **regular** Transvoxel cells are generated. The transition-cell tables
  (`transitionCellClass`, `transitionCellData`, `transitionCornerData`, `transitionVertexData`) ship
  in the package (they are part of the MIT data set and are validated by a `static_assert` in
  `VoxelTerrain.cpp`), but no meshing code calls them.
* **Therefore:** there is no "seamless LOD" / "crack-free LOD transition" behaviour in this build.
  Multi-LOD terrain is not available; the only supported configuration is neighbouring chunks at the
  same LOD.

### 2.2 Vegetation — implemented but not enabled

The `DispatchVegetationTask(Key, Mesh)` call in `OnChunkGenerated` is **commented out**, so no
plants spawn even when `BiomeTexture` and `VegetationConfigs` are set. The supporting code (biome
texture CPU reading, deterministic scatter, an HISM object pool pre-warmed with 256 components) is
present and compiles.

To try it yourself (unsupported / experimental, one line, requires a C++ recompile):

```cpp
// VoxelTerrainComponent.cpp, OnChunkGenerated():
DispatchVegetationTask(Key, Mesh);   // was: // DispatchVegetationTask(Key, Mesh);
```

You must then also add the game-thread consumer that turns the returned `FVegetationInstanceData`
lists into `AcquireHISM(...)` + `AddInstance(...)` calls; the acquire/return helpers already exist.
Treat this as a development preview, not as a shipped feature.

### 2.3 Static lighting

`FVoxelSceneProxy` sets `bStaticRelevance = false` and `bCastStaticShadow = false`; the terrain
cannot use baked lightmaps. Use SkyLight + DirectionalLight (dynamic) and let Lightmass cover the
other static objects in the level.

### 2.4 Platforms

`VoxelTerrain.uplugin` declares `SupportedTargetPlatforms: ["Win64"]` and every module has
`PlatformAllowList: ["Win64"]`; the shipped binaries are Win64. There is no platform-specific code,
but other platforms are neither tested nor shipped, so building them for another platform is an
unsupported port you would have to verify yourself.

### 2.5 No navigation updates, edits are not saved/loaded

* Dug terrain does **not** update `ANavMesh` / Detour navigation; AI pathing is unaffected by edits.
* Edits live only in the in-memory voxel cache. Unloading a chunk discards its edits, and restarting
  the level regenerates terrain from the seed. Persistent voxel storage is not implemented.

### 2.6 The editing path is single-threaded

`ApplyEdit` re-meshes the affected chunks on the game thread (which is why collision updates
immediately). Many large simultaneous edits (e.g. a shotgun burst of 600 cm brushes) cause frame
spikes; keep the per-frame edit amount small or spread it over several frames.

### 2.7 Blueprint support — exposed, but not finished

What is available from Blueprint today: the demo `BP_VoxelTerrain` actor, the `BlueprintReadWrite`
tuning properties, the `BlueprintCallable` `ApplyEdit` node, the `BlueprintNativeEvent` `StreamTick`
override, Blueprint subclasses of `UVoxelTerrainComponent` / `UVoxelGenerator` /
`AVoxelInteractionActor`, and the generator's `Settings`.

Still C++-only (planned, no Blueprint node yet): overriding the custom generator's density / noise
sampling functions, reading the chunk maps and `LocalBounds`, the collision-pool API, and swapping
noise / biome textures at runtime. In other words: the core API is Blueprint-friendly, deeper control
requires C++. See the full table in `Blueprint_Reference_en.md` §1.

---

## 3. Log categories

* `LogVoxelTerrain` — the module log category (`DECLARE_LOG_CATEGORY_EXTERN` in `VoxelTerrain.h`),
  used for noise/biome texture problems (Warning/Error) and module self-check messages. Filter it in
  the console with `Log VoxelTerrain`, or in `DefaultLog.ini` under `LogVoxelTerrain`.
* Chunk generation failures are deliberately silent (a destroyed component or an out-of-date
  in-flight task is simply dropped); if you suspect missing chunks, print `ChunkMeshes.Num()` and
  `RequestedChunks.Num()` in a `StreamTick` override — note that both maps are plain C++ members, so
  this is **C++-only** (there is no Blueprint node for them; log them in
  `StreamTick_Implementation` of a C++ subclass).

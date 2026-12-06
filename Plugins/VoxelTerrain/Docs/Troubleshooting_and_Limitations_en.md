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

The request budget per streaming tick is fixed (12, 24 or 40 depending on the pawn's speed), and a finer
chunk whose coarser parent is already resident is requested ahead of nearer ones, because it is what lets
that parent be released. After a long teleport the closest chunks fill in first. Keep
`LOD0RadiusChunksXY/Z` only as large as you need - the LOD0 window is snapped outward to a multiple of
`2^StreamingMaxLOD`, so a small radius pays for that rounding too - and use `UnloadDelay` (2…5 s) to stop
load/unload thrash when a player hovers near a chunk boundary. `StreamDiag` shows how far from filled the
windows are, and `SelfTest` says `STREAMING NOT SETTLED` when they are not. Measured while travelling
at 8 m/s (`VoxelTerrain.AutoMoveView 2400 1200 0 20 32 3`), a 3 200-cell LOD0 window stayed 264 cells
short and every check carried `RESULT BROKEN (STREAMING NOT SETTLED)` with `overlaps=0`; the same world
once the view stopped reported `Volume overlap: none → RESULT CLEAN` and `RESULT WATERTIGHT` at LOD0,
LOD≤1 and LOD≤2.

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

### "The terrain has light/dark stripes on smooth slopes"

* `VoxelTerrain.NormalSource` must be `0` (area-weighted face normals, the default). `2` selects the
  old density-gradient normals, which are quantised to voxel lattice values and shade a smooth slope
  in bands on purpose of this comparison.
* Changing it only affects chunk meshes built **after** the change. Run `VoxelTerrain.RebuildChunks`
  to drop and re-mesh everything that is already resident.
* Measure instead of guessing: `VoxelTerrain.NormalCheck 2` prints the mean angle between a stored
  vertex normal and the triangles that use it, how many vertices equal their own face average (that is
  the proof the geometry pass ran), and the share of coplanar edge pairs whose endpoint normals differ
  by ≥ 15°. A correct build reads `mean=0.00 deg` and `RESULT NORMALS ARE GEOMETRY-TRUE`.
* A few percent of those coplanar edge pairs stay in any build: at voxel scale the surface is a
  staircase and neighbouring vertices genuinely have different triangle fans. If the terrain must look
  perfectly smooth, that residual is a reason to use a coarser mesh or a smoothing material, not a
  reason to change the normal source.

---

## 2. Known limitations (accurate as of the shipped UE 5.8 build)

### 2.1 LOD — streaming and transition stitching are implemented

* `FChunkKey` carries `LOD`. `UVoxelGenerator::GenerateChunk` scales the sampling stride and the chunk
  world offset by `2^LOD`, while a chunk stays `VoxelConfig::ChunkSize` (64) coarse cells wide — an
  LOD2 chunk covers 4× the volume per axis of an LOD0 chunk.
* `StreamTick` requests LOD `0 … StreamingMaxLOD` (default 2), one window per LOD. Each window is grown
  to a multiple of `2^(StreamingMaxLOD - LOD)` by `VoxelLOD::AlignWindowForCoverage`, and a chunk
  already fully covered by a finer window is skipped (`covered-by-finer` in the `StreamDiag` lines).
* Transition cells **are** generated: `FTransvoxelMesher::GenerateTransitionFace` runs for every face
  of an `LOD > 0` chunk that has a finer resident neighbour (`TransitionMaskFor`), and the boundary
  cells of that chunk take their corner weights from the fine chunk (`FineFaces`). A coarse chunk is
  not meshed at all until the fine neighbours that set its mask are resident (`BuildChunkMeshJob`
  returns false and the request is retried on the next tick).
* `VoxelTerrain.SelfTest [maxLod] [detail] [quantum]` checks the result edge by edge (a shared edge carries the same
  number of triangles, chunk borders agree on vertex positions within `SelfTestQuantumPerVoxel`,
  winding is consistent). A settled shipped-build measurement with 646 / 347 / 529 non-empty chunks
  resident at LOD0 / LOD1 / LOD2 reported 22 199 875 internal edges and `RESULT WATERTIGHT` at LOD≤2,
  with `Volume overlap: none → RESULT CLEAN`.
* Where a crossing is computed is part of the watertight contract. `VoxelLOD::LatticeCrossPoint` solves the
  density crossing and scales it in one step (it replaces the earlier `VoxelLOD::CrossingT` +
  `VoxelLOD::LatticeLerp` pair), and both mesher paths feed it endpoints already lifted into the shared LOD0
  lattice (`VoxelLOD::L0OriginVector` + `L0Global`, `C++_API_Reference_en.md` §8): the chunk origin goes in
  *before* the interpolation and the value is rounded to float once, at its final magnitude. Before that, each path interpolated chunk-local and the
  streaming task added a float chunk offset afterwards — a second rounding. At the shipped 1/64-voxel
  tolerance nothing moved at all (9 201 020 / 13 555 247 / 22 199 875 internal edges before and after, both
  `RESULT WATERTIGHT`), which is what made the residue invisible; the strict 1/1024-voxel probe found
  `cracks=4` at LOD≤1 (1 problem chunk) and `cracks=48` at LOD≤2 (9 problem chunks) around
  (74 100, −51 200, −18 000): chunk (11,−8,−3) LOD0 stored the crossing of a seam edge as
  (74 104.3516, −51 200.0000, −18 000.0000) while chunk (5,−5,−2) LOD1 stored that very crossing as
  (74 104.3438, …) — 0.0078 cm apart, one float ulp at that magnitude and enough to land on opposite sides of
  a 0.0488 cm quantum boundary. A tolerance artefact, not a topology fault, and one that made the strict
  level unusable. With the shared
  lattice space the same world is `RESULT WATERTIGHT` at LOD0 / LOD≤1 / LOD≤2 under the strict probe
  (9 201 072 / 13 555 326 / 22 199 935 internal edges), so `quantum 1024` is now a regression level and not
  The residue under the quantum is gone as well. The crossing parameter used to be solved from the two
  endpoint weights and applied as `PA + t·(PB − PA)`, so the same edge walked from the other end evaluated
  `-WB/(WA-WB)` instead of `-WA/(WB-WA)`; the two differ by about an ulp of `t`, ~1e-6 cm, which no shipped
  tolerance could ever see. `VoxelLOD::LatticeCrossPoint` instead writes the crossing point directly as the
  direction-symmetric weighted average `(WB·PA − WA·PB) / (WB − WA)`, which is antisymmetric under
  `(PA, WA) ↔ (PB, WB)` and so round-to-nearest identical from both ends; a zero weight returns that endpoint
  untouched (a crossing sitting exactly on a lattice point must not drift by an ulp or it becomes a crack),
  and equal weights return the symmetric midpoint. That is what made a stricter probe worth having, and
  `SelfTestQuantumPerVoxel = -1` now asks for the strictest one this check can express: as many steps per
  voxel as the 32-bit edge keys carry over the region being measured, logged against the float32 spacing at
  those coordinates (`1/419430 voxel` = a key every 0.000238 cm against a float32 spacing of at most
  0.009155 cm, so two stored positions one bit apart land on different keys). Under that probe a settled run
  is `RESULT WATERTIGHT` at LOD0 / LOD≤1 / LOD≤2 with 9 201 072 / 13 555 326 / 22 199 935 internal edges
  (`Saved/Logs/World_x_m0_bit.log`) — the same counts the 1/1024 probe gave, which is the point: the strictest
  probe the keys allow and the strict probe agree, in both `NormalSource 0` and `NormalSource 1`
  (`Saved/Logs/World_x_m1_bit.log`), so there is no rounding residue left to absorb.
* The check's own skin filter had a unit error worth knowing when reading a `skipped boundary edges` count:
  the band around the region corner that is treated as a cut boundary rather than a crack was
  `Quantum * 2` — at 1024 steps per voxel that is hundreds of cm wide, wide enough to swallow the LOD skin,
  which is exactly where a coarse/fine seam lives. It is now two quantisation steps (`2.0 / Quantum`).
* The seam bug that used to make this unreliable is fixed. Windows were snapped only to 2 in their own
  units, so an odd bound cut an LOD1 / LOD2 chunk in half: a half-covered coarse chunk is not
  "covered", so it stayed resident and meshed the same surface its finer children meshed. A run in that
  state (5 379 resident chunks) reported `fully redundant=169, partially overlapped=201`, 370 coarse
  chunks duplicated by finer ones, and `cracks=22 911  overlaps=41 664 → RESULT BROKEN` at LOD≤2 - while
  `NormalCheck` still reported the normals as correct, because the normals were never the problem. With
  aligned windows the same world reports no overlaps and no cracks, both at the shipped radii (8 / 2) and
  with an odd test radius (5 / 1).
* What is still a measurement trap: a check taken while the windows are still filling reports cracks
  that are holes in the resident set. `SelfTest` now separates the two - each `SelfTest LOD…` line
  carries `unfilled window cells`, and a BROKEN verdict becomes `RESULT BROKEN (STREAMING NOT SETTLED)`
  when demanded chunks are neither resident, requested nor covered by a finer window. Forcing a check
  every ~6 s while the LOD0 window was only 2 232 / 3 200 filled produced cracks up to 10 132 with
  `overlaps=0` under that label; the same world once settled reported 0.
  The same rule applies to a camera that is still moving, and a moving world is worth checking because it
  is the case where chunks are meshed in a different order. Scheduled after the walk finishes, both
  tolerances are green: `VoxelTerrain.AutoMoveView 1200 600 0 12 34 4` with the check at 175 s gave
  `Volume overlap: none → RESULT CLEAN` and 9 248 332 / 14 111 903 / 22 535 858 internal edges at 1/64
  (`Saved/Logs/World_verify_walk64.log`); `AutoMoveView 2400 1200 0 12 22 3` with the check at 95 s gave
  the same clean verdict and 9 924 224 / 14 999 526 / 23 286 230 internal edges under the strict 1/1024
  probe (`Saved/Logs/World_verify_move_1024.log`) - the region is a different set of chunks after a walk,
  so those counts differ from the stationary ones and both SelfTest runs of one session still agree
  bit for bit. A check fired *during* the moves instead reports
  `fully redundant=0, partially overlapped=0, stuck under finer window=108 → RESULT OVERLAP` and
  `cracks=3 344 / 6 802 → RESULT BROKEN (STREAMING NOT SETTLED)` while LOD0 itself stays
  `RESULT WATERTIGHT`: chunks alive on the unload delay, over a resident set that is mid-update. The
  archived pre-fix run of the same walk showed the same shape (108 / 5 230 / 9 078), so the verdict is
  the streaming state, not a seam defect. Schedule `AutoSelfTest` after the last `AutoMoveView` step plus
  a settle margin.
* Cost of the alignment: the finest window grows by at most `2^StreamingMaxLOD - 1` chunks per axis; in a
  shipped run the LOD0 window went from 1 944 to 3 200 cells, so plan for roughly half again as many
  LOD0 chunks. `VoxelTerrain.StreamRadius <xy> [z] [shell]` changes the radii at runtime, which is how
  the odd-parity cases were verified.
* A chunk kept only by the one chunk of unload slack used to be kept forever, and that was the source of
  both moving-camera failures. After the view moved, a row of LOD0 chunks left in the slack kept meshing
  ground its resident LOD1 parent already covered (`fully redundant=0, partially overlapped=68`), and at
  the outermost streamed LOD a slack ring with no coarser parent to hand the volume over survived every
  tick, which pushed the outer skin of the resident set outside every window and turned the open faces at
  the edge of the streamed region into `cracks=1 311`. Both are gone: slack may not outlive a resident
  parent (at LOD0 too), and slack-only residency now expires with `UnloadDelay`. The same run after the
  fix, with `VoxelTerrain.AutoMoveView 2400 1200 0 12 22 3` and the checks taken 20 s after the last move:
  `resident outside its window=0` at all three LODs, `unfilled window cells=0`, `pending-unload resident=0`,
  no overlaps, all three levels `RESULT WATERTIGHT`.
* `VoxelTerrain.NormalSource 1` (flat face normals) is measured, not guessed, and it is not the shipping
  default (`0`). The geometry is identical — same triangle counts, same `RESULT WATERTIGHT`, same internal
  edge counts — but every triangle gets its own three vertices. On a 146-chunk LOD0 set the same
  1 440 332 triangles went from 741 184 vertices to 4 320 996 (3.00 vertices per triangle against 0.51),
  and the process went from 2.76 to 3.15 GiB physical / 3.97 to 4.54 GiB peak virtual. At the shipped radii
  the mode-1 world reached 9.66 GiB physical and 15.74 GiB peak virtual on a 16 GiB machine and died on a
  49 KiB allocation, `页面文件太小` / the page file being too small. Editing gets 3× slower for the same
  reason (§5: 11.6 ms per edit against 3.9 ms), because the sweep has to copy three times the vertex data
  it is keeping. `NormalCheck` reads correctly there now, but differently: its stored-normal step column is
  zero by construction (no vertex is shared by two faces, so no pair of faces can disagree), which is why it
  logs `0 / 15 563 653 (0.00 %)` instead of the old meaningless `0 / 0`. The shading measure that does apply
  to mode 1 is the geometric shared-edge census, which pairs triangles by bit-exact vertex *positions* rather
  than by vertex indices and so still sees the seams (`NormalCheck LOD2: shared edges (keyed on position
  bits)=8 554 926 dihedral <5=4 805 151 5-15=2 793 410 >=15=956 365 mean=7.13 deg`).
* The watertight check's own edge map is the memory-heavy part of a check, and it is now budgeted, reserved
  and self-measuring. Edge keys are 32-bit positions relative to the region origin instead of 64-bit absolute
  ones (`Quantize` / `UnQuantize` around `Region.Min`), the quantum is narrowed when a region span would not
  fit a 32-bit key (or derived from the region when `quantum -1` asks for the finest probe), and the edge
  count is estimated from the triangle count (`internal edges ≈ 1.5 × triangles`) with a 25 % reserve on top,
  because `Reserve()` is what actually commits the arrays. The budget is `commit headroom − safety margin`,
  where the margin is `max(256 MiB, MemoryGuardReserveMB)`, so a pass cannot quietly take the memory the
  streaming guard is holding back; when the reserve does not fit, the check narrows to a lower LOD and says
  which levels its verdict does not cover. After the fill it reports what the table really cost:
  `SelfTest watertight edge table: reserved 27 764 932 entries, 22 199 935 used, arrays 1.10 GiB, process
  commit +1.11 GiB (42.8 B per entry reserved, 53.6 B per entry used), physical working set +1.10 GiB -> this
  pass stayed inside physical memory, against a model of 48.0 B/entry and a budget of 3.04 GiB`. The measured
  all-in cost is 53-56 B per used entry against the 48 B/entry model, i.e. the model was 10-15 % optimistic,
  which the reserve headroom covers. With the budget covering the reserve, mode 1 at the shipped radii now gets
  a full LOD≤2 verdict (22 199 935 internal edges, `RESULT WATERTIGHT`, `Saved/Logs/World_x_m1_bit.log`); the
  earlier narrowing to LOD≤1 was the budget under-reserving, not a hard machine limit.
* A paging warning in that check is worth understanding before trusting it: it compares the table against
  *free physical* memory while the budget that admits the pass is *free commit* memory minus the margin, and
  on this machine commit is the tighter of the two at every measurement (`system headroom commit 2.77 GiB,
  physical 3.03 GiB`, `Saved/Logs/World_x_m1_bit.log`), so any pass the budget admits also fits free RAM and
  the `will page` warning cannot fire. It is reachable on a machine whose page file is much larger than its
  free RAM, where commit headroom exceeds physical headroom by more than the margin; the observable half on
  this machine is the post-pass line, which says whether the pass stayed inside physical memory, and in every
  run of this round it did. The historical failure mode was commit exhaustion (`页面文件太小`), not paging.
  Streaming itself is governed separately — see `Configuration_Reference_en.md` §6 (`bStreamingMemoryGuard`,
  `MemoryGuardReserveMB`, `MaxResidentChunks`, `VoxelTerrain.MemoryGuard / MemoryReserve / MemoryStats`, and
  the per-tick `Terrain memory:` line).
* Streaming all four LOD levels (`VoxelLOD::MaxLOD` is 3, `StreamingMaxLOD = 3`, e.g.
  `VoxelTerrain.StreamRadius 4 2 2 3`) is **not supported by the current window and transition rules**.
  The windows stay concentric only down to `StreamingMaxLOD = 2`; with four levels the LOD0 window grows to
  twice the shell and shifts down by four chunks in Z (`[-8..8)x[-8..8)x[-8..0)` for `zChunks=2` instead of
  `[-4..4)`), so some LOD0 chunks end up neighbouring chunks two LOD levels coarser, which a Transvoxel
  transition slab cannot express. Measured at radius 4 / 2, where streaming settled completely
  (`requested=0`, `unfilled window cells=0`, `resident outside its window=0`, `Volume overlap: none`) and
  LOD0 and LOD≤1 were still `RESULT WATERTIGHT`, LOD≤2 reported `cracks=5 770` and LOD≤3 `cracks=5 774`, on
  the `x = -51200` face of chunk `(-3, 0, -1)` LOD2 and on LOD0 chunks at the bottom of the shifted window
  with `mask=0`. It also costs 4 300 resident chunks at radius 4 against 2 694 at `StreamingMaxLOD=2`, and
  at radius 8 the resident set reaches 7 286 chunks, streaming had not filled the LOD0 window at 95 s
  (`resident=3 978 / 4 608`, `requested=698`), and the LOD≤1 edge table asked for 858 MiB on a machine that
  no longer had it. Keep `StreamingMaxLOD = 2` until the window builder keeps every level concentric on the
  anchor and the coverage rule refuses a two-level neighbour gap.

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

What the slope filter would see today (`VoxelTerrain.NormalSource 0`, settled shipped radii) is measured by
the `NormalCheck … slope census` line, which counts the stored normals a `Normals[i].Z <= 0.5f` test would
reject: LOD0 867 600 of 3 159 748 vertices (27.46 %), of which 691 429 are at or below 0.25 and 538 438
point sideways or down. Those numbers describe the input to the filter, not any behaviour of the shipped
build: `CalculateVegetationForChunk` contains the test, but its call site is the commented-out
`DispatchVegetationTask`, so nothing is filtered and nothing spawns.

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

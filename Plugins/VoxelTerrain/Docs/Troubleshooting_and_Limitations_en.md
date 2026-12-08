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

The streaming dispatch is bounded by the **in-flight queue**: every tick offers whatever
`MaxConcurrentChunkRequests` (64 by default) can still hold, with a per-window floor of 12 / 24 / 40
depending on the pawn's speed, and a finer chunk whose coarser parent is already resident is requested
ahead of nearer ones, because it is what lets that parent be released. A coarse chunk is held back until
the finer neighbours its seam must match are resident, which is why the outer rings appear *after* the
volume around the pawn instead of together with it. After a long teleport the closest chunks fill in first:
at the shipped windows, 3 200 LOD0 chunks are fully resident **15.2 s** after the first streaming tick and
the whole 5 324-chunk set at **20.3 s** on an 8-core / 16-thread machine (290-335 chunks/s). `StreamDiag`
tells you which side you are limited by: a large per-chunk `queue` means the thread pool is full (the
machine, not the plugin, is the limit), while a `queue` near zero with chunks trickling means the radii,
the pawn speed or the memory guard are. Note that this is a wall-clock fix, not a frame-rate one:
`StreamDiag fps` measures 122.5-123.0 fps with the whole set resident under the old fixed-per-tick dispatch
and 123.0-125.1 fps under this one. Keep
`LOD0RadiusChunksXY/Z` only as large as you need - the LOD0 window is snapped outward to a multiple of
`VoxelLOD::WindowAlign` (two chunks; `VoxelTerrain.AlignPolicy 1` snaps it to `2^StreamingMaxLOD`), so even a
small radius pays for that rounding - and use `UnloadDelay` (2…5 s) to stop
load/unload thrash when a player hovers near a chunk boundary. `StreamDiag` shows how far from filled the
windows are, and `SelfTest` says `STREAMING NOT SETTLED` when they are not. Measured while travelling
at ~8 m/s (`VoxelTerrain.AutoMoveView 2400 1200 0 20 32 3`, one hop every 3 s), the windows are now fully
resident **15.2 s** (LOD0) and **20.3 s** (LOD1/LOD2) after the first streaming tick - as the travel
begins - and the checks issued mid-travel report `Volume overlap: none → RESULT CLEAN` and
`RESULT WATERTIGHT` at LOD0, LOD≤1 and LOD≤2. Before the queue-based dispatch the same run left the
3 200-cell LOD0 window 264 cells short and every check carried `RESULT BROKEN (STREAMING NOT SETTLED)`
with `overlaps=0`: the streaming could not outrun the camera, it was not a seam defect.

**A second kind of "empty then created" is a teardown, and it is only half addressed.** A resident chunk whose
transition mask changed (a finer neighbour arrived next to it, or one was unloaded) has its geometry *removed*
before its replacement is generated, so it sits empty for the whole worker task. Measured while the view
travelled one chunk every 5 s, that hole is 206–382 ms per chunk and 24–72 chunks are in it at any moment
(`StreamDiag coverage gaps: … 70 chunk(s) had no geometry during a re-mesh (mean 222 ms, max 382 ms)`).
`Replace Chunk Mesh In Place` removes that column — and opens a worse one: in the same moving-view run the
resident set stops being watertight (`cracks=7835` at LOD≤1, `cracks=15996` at LOD≤2, over 40 LOD1 chunks) where
the teardown path is `RESULT WATERTIGHT` three times. It is therefore shipped off, and the holes remain the
lesser of the two faults. `VoxelTerrain.RemeshInPlace 1` turns it on if you want to look at that seam fault; the
censuses that narrow it are in Architecture_and_Performance §2.

`StreamDiag coverage gaps` is the line that tells the two causes apart, and it also separates a hole from a
region that is merely not refined yet: `open now: 16 demanded cell(s) without geometry of their own, 4 of
them still covered by a coarser resident chunk` means 4 of those 16 cells are drawing terrain from a coarser
chunk and 12 are genuinely empty. What the streaming side cannot make smaller is worker throughput — at the
shipped windows a cold load still needs ~5 s for the LOD0/LOD1 rings and ~10 s for the LOD2 ring, because each
chunk costs `voxels 24-25 ms` plus `regular mesh 4-5 ms`.

### "I fall through the terrain I just dug / there is no collision at all"

* `bGenerateCollision` must be `true` (it is by default).
* Collision only exists inside the `CollisionRadius` box (in chunks) around the pawn; chunks outside
  that box are visual only. Increase `CollisionRadius` (about (2,2,2) is the practical maximum).
* The pool pre-warms 256 components; if a scene needs more simultaneous collidable chunks, call
  `PrewarmCollisionPool(N)` yourself (C++) or reduce `CollisionRadius`.
* Collision is cooked as **complex** (`bUseComplexAsSimpleCollision = true`), so it matches the dug
  surface exactly but costs more than convex primitives.
* After an edit the collider is rebuilt by the per-frame collision ticker, not inside the click, so it can
  be `chunks_touched / CollisionRebuildsPerTick` frames behind the surface you see (2-3 frames with the
  default 3 and a 300 cm brush). If you dig and immediately stand on what you dug, raise
  `CollisionRebuildsPerTick` (`VoxelTerrain.CollisionRebuildsPerTick 16`); `VoxelTerrain.EditStats` reports
  how much of the edit call was collision and how much the ticker took. A chunk that streamed out or left
  the `CollisionRadius` box before its rebuild ran is rebuilt when it comes back.

### "The frame rate falls when the camera goes down (or underground), but not when I walk sideways"

This is draw volume, not streaming, and it is measurable in the log (§7 of Architecture has the table):

* Watch the tail of every `StreamDiag fps` line: `resident N chunks, M with geometry, X.XX M triangles`.
  Underground the same windows carry more geometry (measured on the shipped map: 1 522 chunks with geometry
  and 14.1 M triangles at the surface, 1 994-2 051 and 17.3-18.0 M at -470 m), and the frame rate follows it
  (124-126 fps settled at the surface, 104-110 fps settled deep, 164-170 fps in the descent windows that
  happened to hold little geometry).
* Confirm it is the GPU: in the CSV profiler, `GPUTime` and `Exclusive/RenderThread/EventWait` rise while
  `GameThreadTime` does not, and `RHI/PrimitivesDrawn` / `RHI/DrawCalls` rise with it.
* What helps: fewer resident triangles at LOD0 near the camera, which is why the shipped defaults are
  `LOD0RadiusChunksXY 4` and `LOD0RadiusChunksZ 1`. Measured inside one session with
  `VoxelTerrain.AutoStreamRadius` - two window configurations, same process, same camera, walking at the
  surface: `4 1 2` = 2 004 resident chunks, 808 with geometry, 7.34 M triangles, 145-147 fps; `8 2 2` =
  5 324 resident chunks, 1 752 with geometry, 15.84 M triangles, 120-121 fps. Half the resident chunks and
  half the triangles for +21 % frame rate. Absolute frame rates from two separate `-game` runs are not
  comparable (Architecture §8 has the focus note); only in-session comparisons like this one are. Those two
  numbers were recorded before the window-alignment change; under `VoxelTerrain.AlignPolicy 1` they still hold,
  under the shipped rule the same windows are smaller (Architecture §7 has both, including the deep-view half:
  `8 2 2` at -1 600 m is 5 324 resident / 14.81 M triangles / 123.5-124.0 fps under mode 1 and 4 225 resident /
  13.48 M triangles / 124.6-125.8 fps under mode 0, and `4 1 2` there is 1 850 / 10.73 M / 124.6-125.8).
  The shipped window on the current build measures 1 850 resident / 751 with geometry / 6.81 M triangles at
  **154.2-154.5 fps** walking at the surface and 124.6-125.1 fps settled at -1 600 m (`audit_surface.log`,
  `audit_deep2.log`, `margin_822.log`; Architecture §7). Shrinking the shell to 1 (`VoxelTerrain.AutoStreamRadius 4 1 1 2`)
  measures 1 110 / 440 / 3.90 M at **164.3 fps** at the surface and 1 181 / 554 / 4.90 M at **148.9-149.9 fps** at -1 600 m,
  and it is now watertight - but the `StreamDiag` window lines show why that is not free: its coarsest window is 8 LOD2
  chunks wide (2 048 m across) where `4 1 2` streams 10 (2 560 m) and `8 2 2` streams 12 (3 072 m). Shell 1 buys frames by
  streaming less world, which is a legitimate dial and not a free win (Architecture §7 has the whole comparison, including
  `maxLod 3`, which reaches 4 096 m for 1 517 resident chunks at 131 fps deep).
* What does not help, measured on this map: `r.HZBOcclusion 1` (124.5-124.7 fps, and
  `DrawCall/BeginOcclusionTests` stays 0.00), `r.AmbientOcclusion.Compute 0` (125.1-125.2 fps), and trying to
  keep the view distance by raising `LODShellChunks` (`4 1 4` measured 33.46 M resident triangles and 101 fps,
  worse than the default). Dropping the depth prepass does not help either: `r.EarlyZPass 0` in a `[Startup]`
  block of a `ConsoleVariables.ini` passed with `-cvarsini=` (renderer cvars cannot be set from `-ExecCmds`)
  measures 124.9-125.0 fps settled with `DrawCall/Prepass` still at 424 submissions a frame, and `r.Nanite 0
  r.VirtualTextures 0` on top of it measures 124.3 fps - `ShouldForceFullDepthPass` forces the full depth pass
  whenever Nanite is on. The depth prepass the terrain is drawn in twice is forced by the project's
  renderer settings (Lumen and Nanite are on here), not by the terrain.

### "Nothing is rendered" in a window that is drawing millions of primitives

A chunk mesh is only the solid/air boundary. Put the camera inside ground and every surface around it faces
away from it, so all of it is back-face culled: the window reads as "no terrain" while the renderer keeps
submitting the chunks around you (measured in that state: 8.5 M primitives and 900 draw calls a frame). On the
shipped map a `-game` run that teleports the view target down 25 × 20 m ends at Z = -470 m, and every step
below Z = 0 reports `SOLID rock … weight -127` - which is the state every "go down and measure" run here used
to be in, and why the windows those runs opened looked empty. Note that the underground frame rates quoted
above are draw-volume numbers for a buried camera, not a view a player ever has.

* `VoxelTerrain.ProbeAt [x y z]` answers it in one line: solid or air, the voxel weight, and how far that
  column's terrain surface is from the position. `VoxelTerrain.AutoMoveView` prints the same sentence after
  every move.
* `VoxelTerrain.AutoMoveView` now stops before burying the view target (`keepInAir`, default 1) and logs that
  it stopped. Pass `… <sweep> 0` as the last two arguments to dig through the ground on purpose.
* A player who digs gets an air pocket. To measure the frame rate of the view a player actually has
  underground, carve a cavity first (`VoxelTerrain.BenchEdit`) and move the camera into that.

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

### "There is a hard edge where a transition band meets the regular surface"

* That edge has two causes and only one of them is shading. `VoxelTerrain.SeamCheck 2` separates them:
  it censuses every position a resident mesh uses more than once and splits them into *intra-chunk*
  (a chunk's regular boundary layer and its own transition slab, which write the same position twice)
  and *cross-chunk* (a same-LOD neighbour, or a coarse slab meeting the finer chunk), and on shared
  edges it prints the dihedral fold of the two faces next to the normal step.
* When the intra-chunk line reads `bitwise-identical=0` with a max step over 15°, the shading is
  discontinuous across geometry that is continuous. `VoxelTerrain.NormalSource 3` welds it: the same
  run then reads `intra-chunk regular<->slab shared verts=7214 bitwise-identical=7214 mean=0.0000 deg
  max=0.0000 deg` (`Saved/Logs/gate_final.log`), on the same watertight edge counts, for +10.9 % of
  meshing time and −0.41 % of the settled frame rate. Mode 3 only affects chunks meshed **after** the
  switch, so `VoxelTerrain.RebuildChunks` is part of the fix, and the line to wait for is
  `RebuildChunks: every resident chunk is now meshed under normal source 3` — a coarse chunk keeps its
  mesh while its finer voxel sources are still in flight, and `SeamCheck` marks a set that is still
  half migrated `MIXED` instead of reporting numbers that look like a mesher result.
* What mode 3 does not change, and why that is not a defect: at an LOD interface the normal step and
  the geometric fold are the same reading — at LOD2, slab against finer chunk, 25.86° of step against
  24.10° of fold, 4 498 of 7 598 shared edges folded by ≥ 15°. Those are real creases, produced by
  representing one surface at 4× the cell size, and no choice of normal removes a crease without
  moving a vertex, which the watertight contract forbids (see §2.9). The shading-only population that
  is left is the `attribution` line `flat geometry with normals >= 15 deg apart`: 30 / 362 / 1 053 edges
  at LOD0 / LOD1 / LOD2 out of 112 057 cross-mesh edges.

---

### "The editor crashes when a session stops, with a worker thread inside `GenerateChunk`"

* Symptom: an access violation reading `0xFFFFFFFFFFFFFFFF` whose stack ends in
  `UVoxelGenerator::GenerateChunk` ← `UVoxelTerrainComponent::SpawnChunkAsyncTask`'s lambda ←
  `TAsyncQueuedWork<void>::DoThreadedWork`, while the log already shows `BeginTearingDown for
  /Game/Map/UEDPIE_0_…`, `UWorld::CleanupWorld … bSessionEnded=true` and the audio threads exiting. The crash is
  not in the terrain: it is a chunk worker that outlived the object it was generating for.
* Why: chunk generation is dispatched with `Async(EAsyncExecution::ThreadPool, …)` and no task handle, so nothing
  ever waits for it. The worker validates its `TWeakObjectPtr<UVoxelGenerator>` when it *starts* and then spends
  tens of milliseconds inside `GenerateChunk`. Stopping a PIE session runs `UWorld::BeginTearingDown`, then
  `CleanupWorld` with `bSessionEnded=true`, then a garbage collection - which frees the generator (and this
  component) while a worker dispatched a moment earlier is still inside that call. A second race sits next to it:
  `LoadNoiseTextureData()` replaces the process-wide `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D`
  on every `BeginPlay` of every component instance, so a PIE instance starting or stopping re-places the arrays
  that another instance's workers are still sampling - and `TexFbm2D` / `TexFbm3D` used to iterate them through a
  *reference* to the static.
* Fix, both halves. (1) `VoxelGenerator.cpp`: the samplers no longer touch the statics. `TexFbm2D` and `TexFbm3D`
  read a **per-thread snapshot** (`VoxelNoiseTables::Get()`), and the only way to replace the tables is
  `VoxelNoiseTables::Publish(New2D, New3D)`, which swaps both halves under a lock and bumps a version counter the
  snapshots compare against. A snapshot is what keeps the array a sample is walking alive; a copy *per sample*
  would have worked too but costs two reference-count operations per call, and `TexFbm3D` is called twice per voxel
  a cave can reach. (2) `VoxelTerrainComponent.h/.cpp`: `WorkerTasksInFlight` (a `TSharedPtr<std::atomic<int32>>`,
  held by an `FWorkerTaskGuard` declared first in every worker body) counts the tasks that are inside `GenerateChunk`
  or the vegetation cook, and `WaitForWorkerTasks()` blocks the game thread until it reaches zero. It runs from
  `FWorldDelegates::OnWorldBeginTearDown` - the earliest teardown signal, broadcast by `UWorld::BeginTearingDown`,
  before `CleanupWorld` and long before the garbage collection - and again from `EndPlay`, before the collision
  pools are destroyed. The wait is bounded (15 s default) and reports `WaitForWorkerTasks: N worker task(s) still
  running after … s` instead of hanging if a worker is stuck for some other reason.
* How to see it work: every teardown prints one line, in the usual case with 0 in flight. A session quit one second
  after a `VoxelTerrain.AutoStreamRadius 8 2 2` jump - i.e. with the queue full - prints
  `StreamDiag teardown: 12 chunk worker task(s) were in flight when DIM-2 began tearing down; waited 0.11 s for them
  (2155 resident chunks left)` between `BeginTearingDown for /Game/Map/DIM-2` and `UWorld::CleanupWorld …
  bSessionEnded=true`, and then exits normally (`Saved/Logs/audit_heavyquit3.log`). An idle teardown prints
  `0 chunk worker task(s) were in flight … waited 0.00 s` (`Saved/Logs/audit_822.log`), which is what makes the line
  useful in a crash report: its absence means the barrier never ran, not that there was nothing to wait for.
* A worker that gives up before generating anything reports back instead of leaving its dispatch record behind:
  `ForgetRequestedChunk` clears the `RequestedChunks` entry on the game thread (`Verbose`). Without it a chunk whose
  generator disappeared mid-flight is never re-requested - a hole that only shows up when the camera returns to that
  place - and the record keeps eating one slot of `MaxConcurrentChunkRequests`, which throttles every other window
  for the rest of the session.
* After changing `UVoxelTerrainComponent` (a new member), a **DebugGame** target has to be rebuilt from a closed
  editor: Live Coding refuses (`Unable to build while Live Coding is active`) and cannot add a member to the class
  layout of an object that is already instantiated in the running editor anyway.

---

## 2. Known limitations (accurate as of the shipped UE 5.8 build)

### 2.1 LOD — streaming and transition stitching are implemented

* `FChunkKey` carries `LOD`. `UVoxelGenerator::GenerateChunk` scales the sampling stride and the chunk
  world offset by `2^LOD`, while a chunk stays `VoxelConfig::ChunkSize` (64) coarse cells wide — an
  LOD2 chunk covers 4× the volume per axis of an LOD0 chunk.
* `StreamTick` requests LOD `0 … StreamingMaxLOD` (default 2), one window per LOD. Each window is grown
  to a multiple of `VoxelLOD::CoverageAlignment(LOD, …)` - two chunks per level below the outermost,
  computed with the effective MaxLOD, i.e. after a memory-guard cut - by `VoxelLOD::AlignWindowForCoverage`,
  and a chunk already fully covered by a finer window is skipped (`covered-by-finer` in the `StreamDiag`
  lines). `VoxelTerrain.AlignPolicy [0|1] [delaySec]` switches that rule with the older `2^(MaxLOD-LOD)` rounding.
* Transition cells **are** generated: `FTransvoxelMesher::GenerateTransitionFace` runs for every face
  of an `LOD > 0` chunk that has a finer resident neighbour (`TransitionMaskFor`), and the boundary
  cells of that chunk take their corner weights from the fine chunk (`FineFaces`). A coarse chunk is
  not meshed at all until the fine neighbours that set its mask are resident (`BuildChunkMeshJob`
  returns false and the request is retried on the next tick).
* `VoxelTerrain.SelfTest [maxLod] [detail] [quantum]` checks the result edge by edge (a shared edge carries the same
  number of triangles, chunk borders agree on vertex positions within `SelfTestQuantumPerVoxel`,
  winding is consistent). The settled `8 2 2` regression at -1 600 m measures 439 / 404 / 529 non-empty chunks
  resident at LOD0 / LOD1 / LOD2, 20 200 921 internal edges at LOD≤2 and `RESULT WATERTIGHT`, with
  `Volume overlap: none → RESULT CLEAN` (`World_next64_newalign.log`). Under `VoxelTerrain.AlignPolicy 1` the same
  preset is 646 / 347 / 529 chunks and 9 201 020 / 13 555 247 / 22 199 875 edges (`World_next64_oldalign.log`),
  which is the set of numbers earlier sessions of this project quoted.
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
* Cost of the alignment: the finest window grows by at most `VoxelLOD::WindowAlign - 1` = 1 chunk per axis; the
  older rule (`AlignPolicy 1`) grew the LOD0 window from 1 944 to 3 200 cells in the same `8 2 2` run, which is why
  it pays for about half again as many LOD0 chunks. `VoxelTerrain.StreamRadius <xy> [z] [shell] [maxLod]` changes
  the radii at runtime, which is how the odd-parity cases were verified.
* `LODShellChunks 1` and `StreamingMaxLOD 3` are no longer broken; both used to fail at the plane where two LOD windows
  end at the same place, and the fix is a window rule. The history is worth keeping because the symptom was misleading.
  The first failure was a stall: 9 of the 224 LOD2 cells a `4 1 1 2` window demands at -1 600 m (mode 0) or 15 of 141
  (mode 1), `requested=0`, the resident count frozen 50 s after the movement stops, `AutoSelfTest` reading
  `RESULT BROKEN (STREAMING NOT SETTLED)` with 2 310 / 811 cracks. Making the coarse request wait coverage-aware
  (`&& !VoxelLOD::IsCoveredByFiner(Fine[i], CachedWindows)` in `BuildChunkMeshJob`) cleared that - the window filled
  completely (224 of 224, `requested=0`, 162.3-162.8 fps) - and what remained is what it had been hiding:
  `cracks=1983` on five LOD2 chunks with `mask=0`, all of them at the plane where the LOD0 window ends. Two defects were
  stacked under that line: `AlignWindowForCoverage` rounded only the low bound and re-derived the high bound from an
  aligned *size*, which shifts a window instead of growing it, and alignment by itself cannot guarantee that a level
  interface exists because coverage is decided by the *finer* window. `VoxelLOD::EnsureNestingMargin` (rule 8 of
  `VoxelLODUtil.h`) now grows every coarser window until at least one whole chunk of its own is left between it and the
  footprint of the level below, on all six sides; `MinNestingMarginChunks` (default 1) sets it, the console command
  `VoxelTerrain.NestingMargin <n>` changes it at runtime for measurement, and each `StreamDiag LOD<n>` line reports what
  was computed (`nesting-margin=N`, with a warning when it is 0). After the fix the `4 1 1 2` walk at -1 600 m is
  `RESULT CLEAN` and `RESULT WATERTIGHT` at LOD0 / LOD≤1 / LOD≤2 (1 684 902 / 3 869 620 / 7 707 591 internal edges,
  6 666 / 7 558 / 13 323 skipped boundary), 1 181 resident, 554 with geometry, 4.90 M triangles, 148.9-149.9 fps, 0 churn,
  physical 3.22 GiB / commit 4.09 GiB (peak 4.49), guard on at cut level 0; at the surface the same window is watertight
  too (1 110 resident, 3.90 M triangles, 164.3 fps) where the pre-margin build cracked 1 396 edges at 1 040 resident.
  `maxLod 3` passes at both heights (`margin_lod3_deep.log` 1 517 resident, 4 levels watertight, 131.1-131.5 fps, peak
  commit 5.59 GiB; `margin_lod3_surface.log` 1 110 resident, 6.02 M triangles, 143.2-144.2 fps, peak commit 4.76 GiB).
  `8 2 2` is byte-identical with the rule in place - shell 2 already reports `nesting-margin=2` - so nothing that shipped
  before changed behaviour. What shell 1 does change is range: see the measurement paragraph above and Architecture §7.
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

`ApplyEdit` writes voxels, re-meshes the affected chunks and updates the render proxy on the game
thread; the collision section of those chunks is rebuilt afterwards by the per-frame collision ticker,
`CollisionRebuildsPerTick` chunks at a time (Architecture §5 has the measured cost of both). Many large
simultaneous edits (e.g. a shotgun burst of 600 cm brushes) still cause frame spikes: the re-mesh is the
part that is synchronous, and the collision cook is capped at 2 ms per frame whatever
`CollisionRebuildsPerTick` says. Keep the per-frame edit amount small or spread it over several frames.

An edit and a coarse chunk being meshed on a worker can therefore touch the same `FVoxelChunkData`: `ApplyEdit`
writes voxel values in place while `BuildChunkMeshJob` hands a worker the resident fine chunks as sources. That is a
benign race, not a crash, and it is not fixed because the cheap fix does not exist: `FVoxelChunkData` is allocated
once at `VoxelConfig::PaddedStride`³ samples and never resized (`FVoxel` is a single weight), so the array a worker
is reading cannot move or be freed under it - at worst one border voxel of one transition face is read mid-write,
and the edit has already bumped that chunk's `ChunkVersions` entry, so the mesh is rebuilt on the next tick. Putting
a lock or an atomic copy in the mesher would pay for every chunk to protect against one frame of a rare case.

### 2.7 Blueprint support — exposed, but not finished

What is available from Blueprint today: the demo `BP_VoxelTerrain` actor, the `BlueprintReadWrite`
tuning properties, the `BlueprintCallable` `ApplyEdit` node, the `BlueprintNativeEvent` `StreamTick`
override, Blueprint subclasses of `UVoxelTerrainComponent` / `UVoxelGenerator` /
`AVoxelInteractionActor`, and the generator's `Settings`.

Still C++-only (planned, no Blueprint node yet): overriding the custom generator's density / noise
sampling functions, reading the chunk maps and `LocalBounds`, the collision-pool API, and swapping
noise / biome textures at runtime. In other words: the core API is Blueprint-friendly, deeper control
requires C++. See the full table in `Blueprint_Reference_en.md` §1.

### 2.8 A recreated scene proxy does not re-upload the chunks that are already resident

`CreateSceneProxy()` returns an empty `FVoxelSceneProxy`: it does not replay `ChunkMeshes` into the new proxy. If the
render proxy is ever recreated - `TerrainMaterial` swapped in the Details panel, the component unregistered and
registered again, a level-streaming cell brought back - the terrain draws nothing until those chunks are meshed
again, while their CPU meshes and voxel caches stay resident for nothing. Nothing in the plugin or the demo level
triggers a recreation today (no `MarkRenderStateDirty`, `RecreateSceneProxy` or visibility toggle is called on the
component), so this is a latent gap rather than a reproducible bug; it is listed because "terrain is gone but the
memory statistics still say 1 850 resident chunks with geometry" is what it would look like.

The re-upload belongs in `FVoxelSceneProxy::CreateRenderThreadResources` - the render-thread point at which
`GetScene()` is valid, which is where `AddChunk_RenderThread` reads the feature level - and not in
`CreateSceneProxy`, which runs on the game thread before the proxy is in the scene and would need the resident meshes
copied into the proxy first.

### 2.9 Normals across a chunk boundary are each side's own average

`VoxelTerrain.NormalSource 3` welds the duplicate positions **inside** one chunk mesh, which is the
population that had no geometric cause (a chunk's regular boundary layer against its own transition
slab). It does not weld across chunk boundaries, and it cannot, with no cost and no risk, for two
reasons that are properties of this mesher rather than unfinished work:

* At an **LOD interface** the normal step equals the geometric fold (LOD2 slab-vs-finer: 25.86° step,
  24.10° dihedral, 4 498 of 7 598 edges folded ≥ 15°). The coarse side represents the surface at 4× the
  cell size; making its shading agree with the fine side's would mean moving or re-splitting vertices,
  which the watertight contract forbids (`Positions` and `Indices` are regression-locked).
* At a **same-LOD boundary** both sides meet at a genuinely flat place yet still disagree, because each
  chunk averages only the triangles it owns: the ring of faces around a shared boundary vertex is split
  between two chunks and neither sees the other's half. The population is small — `flat geometry with
  normals >= 15 deg apart`: 30 / 362 / 1 053 edges at LOD0 / LOD1 / LOD2, out of 112 057 cross-mesh
  edges — and the mean step there (4.85° / 6.10° / 9.14°) is mostly the voxel staircase, which stays in
  any build.

What closing it would take is a single-owner rule: for a position that lies on an LOD interface or a
chunk boundary, one side computes the normal from the triangles incident on **both** sides and the other
adopts the same number. Both variants of that are a meshing-cost decision rather than a shading option
— generating a vote-only shell of the neighbour's boundary cells inside a chunk that does not own them,
or handing a chunk its neighbour's seam normals, which needs an ordering guarantee (a value read from a
neighbour meshed under the previous settings is one iteration stale and the two sides then disagree
again) and a shared cache, which the streaming design deliberately does not have. `SeamCheck` is written
so that decision can be measured: it reports the fixable population separately from the geometric one,
and it re-runs unchanged on a build that implements either variant.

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
* Every world teardown prints `StreamDiag teardown: N chunk worker task(s) were in flight when <world> began tearing
  down; waited X s for them (M resident chunks left)`, including the normal `0 … 0.00 s` case - see §1 for what the
  line proves and what its absence would mean.
* Two reports are `Verbose` and therefore hidden at the default filter: `ForgetRequestedChunk: chunk (x, y, z) LOD n
  - its generation task gave up before producing a result` and `OnChunkGenerated: dropped the result for chunk …, it
  is no longer requested`. Raise the filter (`Log VoxelTerrain Verbose`) when a window fills slowly or a hole stays.

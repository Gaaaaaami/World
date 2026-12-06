# Architecture and Performance

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

Everything in this file describes what the shipped code **actually** does (UE 5.8, Win64).

---

## 1. Pipeline overview

```
          ┌──────────────────────────── game thread ────────────────────────────┐
          │                                                                     │
FTSTicker 0.16s ──► StreamTick()                                                │
          │            │  collect candidate chunks around the pawn              │
          │            │  sort by distance, dispatch ≤ budget                  │
          │            ▼                                                        │
          │      SpawnChunkAsyncTask(Key, Version)                              │
          │            │  (weak ptrs + by-value payload)                       │
          │            ├──────────────────────► thread pool ────────────────┐   │
          │            │                          GenerateChunk (67³ density)│  │
          │            │                          GenerateRegular (marching) │  │
          │            │                          world offset + planar UV   │  │
          │            │                          bounds                     │  │
          │            │        AsyncTask(GameThread) ◄──────────────────────┘  │
          │            ▼                                                        │
          │      OnChunkGenerated(Key, Mesh, VoxelData, Version)               │
          │            │  version guard → ChunkMeshes / ChunkVoxelData         │
          │            │  LocalBounds += Mesh->Bounds                          │
          │            ▼                                                        │
          │      ENQUEUE_RENDER_COMMAND(AddVoxelChunk)                         │
          │                                                                     │
FTSTicker 0.33s ──► ProcessCollisionQueue()  (pool of UProceduralMeshComponent)│
          │                                                                     │
ApplyEdit() ──► SDF stamp into ChunkVoxelData (+ halo into 26 neighbours)      │
          └───────► GenerateRegularPartial → bounds → ENQUEUE_RENDER_COMMAND   │
                    → CreateMeshSection_LinearColor on the chunk's PMC          │
                                                                                │
          ┌─────────────────────────── render thread ───────────────────────────┘
          │ FVoxelSceneProxy: per-chunk FPositionVertexBuffer / FStaticMeshVertexBuffer
          │                   / FColorVertexBuffer / FRawStaticIndexBuffer / FLocalVertexFactory
          └ GetDynamicMeshElements: 1 FMeshBatch per chunk per visible view
```

Reading the diagram: the 0.16 s ticker triggers `StreamTick()`, which collects the candidate chunks
around the pawn, sorts them by distance and dispatches async tasks within the budget; the thread pool
finishes "density generation → marching → world offset and planar UVs → bounds" and returns to
`OnChunkGenerated()` on the game thread, which applies the version guard, writes the caches, expands
the bounds and hands the mesh to the render thread through `ENQUEUE_RENDER_COMMAND`. The 0.33 s ticker
drives collision-pool maintenance; `ApplyEdit()` takes the fully synchronous path instead (write
voxels + halo → partial re-mesh → push to the render proxy → update that chunk's
`UProceduralMeshComponent` section).

**There is no per-frame component tick**: `PrimaryComponentTick.bCanEverTick = false`. Streaming and
collision maintenance hang off `FTSTicker::GetCoreTicker()` handles and are removed in `EndPlay()`.

---

## 2. Streaming (`StreamTick_Implementation`)

1. **Anchor**: `World->GetFirstPlayerController()` → `GetPawnOrSpectator()` → `GetActorLocation()`.
   No pawn means no streaming (this is why an empty level with no PlayerStart shows nothing).
2. **LOD windows**: `VoxelLOD::BuildLODWindows` builds one half-open window per LOD level from
   `LOD0RadiusChunksXY`, `LOD0RadiusChunksZ` and `LODShellChunks`; each window is moved onto the
   pawn's chunk at that LOD and then grown to a multiple of `2^(StreamingMaxLOD - LOD)` by
   `VoxelLOD::AlignWindowForCoverage`. The alignment is not cosmetic: coverage is decided in LOD0
   units, and a window bound that falls inside a coarser chunk leaves that chunk meshing the volume its
   own finer children mesh. Before this was fixed, `VoxelTerrain.OverlapCheck` counted 169 fully
   redundant and 201 partially overlapped chunks and `SelfTest` reported the resulting seams as
   cracks; with aligned windows every coarse chunk is either fully covered or fully outside, and the
   LOD0 window grows by at most `2^StreamingMaxLOD - 1` chunks per axis.
3. **Candidates**: per LOD window, every chunk that is neither resident nor already requested and is
   not fully covered by a finer window. A finer chunk whose coarser parent is already resident is
   requested before anything nearer, because it is the only thing that can release that parent.
4. **Budget**: `MaxRequestsPerTick` = **12**; **24** when the pawn speed is `> 2000 cm/s`
   (`SpeedSq > 4 000 000`); **40** when it is `> 3162 cm/s` (`SpeedSq > 10 000 000`). Coarse shells
   get a third of the budget, the finest LOD the rest.
5. **Unload**: three different cases, decided in this order. (a) A chunk fully covered by a finer window
   whose finer children are all resident or requested is reclaimed at once. (b) A chunk **strictly inside**
   its own window, and not sitting inside a coarser chunk that is still resident, is kept unconditionally.
   (c) Everything else — kept only by the one chunk of unload slack, or already beyond it — is decided by
   `ChunkLastActiveTime` against `UnloadDelay`, so slack is a thrash guard with a timeout rather than a
   permanent shell. Reclaiming releases the CPU-side mesh, the voxel cache, the version entry, the
   requested flag, the collision proxy (returned to the pool) and, through `RemoveChunk_RenderThread`, the
   render-thread buffers.

Case (b)/(c) is where the two moving-camera failures were. Slack used to keep a chunk forever, and a chunk
kept only by slack is a child of a coarser chunk whose own window still wants that volume: after a move the
leftover LOD0 row meshed the same ground as its resident LOD1 parent (`partially overlapped=68`), while at
the outermost streamed LOD a slack ring with no coarser parent survived every tick and pushed the outer skin
of the resident set outside every window, which `SelfTest` then read as `cracks=1 311` instead of as skipped
boundary edges. `VoxelTerrain.SelfTest` now prints the index box the resident chunks of each LOD actually
occupy next to the window they were asked to fill (`resident index range …, resident outside its window=N`),
so the two states cannot be confused.

Consequence of the fixed budget: after a teleport the terrain fills in **from the inside out** over a
few ticks (at most `MaxRequestsPerTick` chunks per 0.16 s). `StreamDiag` (one set of lines every 15 s)
prints each window, its alignment and its cell / covered-by-finer / resident counts - read that first
when a check reports overlaps. If chunks flicker while a pawn moves back and forth across a chunk
boundary, increase `UnloadDelay`.

### The streaming memory guard (`UpdateStreamingMemoryGuard`)

Streaming is the only part of the plugin whose footprint grows with the world, so it is the part that can
outrun a machine: every resident chunk holds its voxel cache, a CPU-side mesh and a GPU copy of it, and
the configured windows settle at several thousand chunks. When the machine cannot hold them the process
does not degrade, it dies in `FMemory::Malloc` ("Ran out of memory allocating N bytes"), usually on the
render thread while a chunk's vertex buffer is being created - that is what the crash reports under
`Saved/Crashes` recorded.

With `bStreamingMemoryGuard` on, each `StreamTick` reads `FPlatformMemory::GetStats()` and asks one
question: is there more than `MemoryGuardReserveMB` of **commit** headroom left (commit = the page-file
limit minus what every process has committed, which on Windows is the quantity that actually runs out
first). If not, it streams at a smaller setting instead of requesting more chunks, giving up the cheapest
geometry first: the outermost LOD shell, then the next, and only after every shell is gone the window
radii - and what it gives up is reclaimed on the spot, skipping `UnloadDelay`, because reclaiming it is
the point. Physical headroom is logged next to commit headroom but never acts on it: free physical memory
on Windows includes other processes' reclaimable working sets, so it is not a budget.

The commit test already carries the "is it the terrain's fault" question: headroom is measured after the
engine baseline and the terrain have taken their share, so a terrain small enough to fit cannot make the
test fire, and a shortage caused by something else is not fixed by emptying the world. One guard tick per
few seconds logs the state, with what each part costs measured rather than modelled:

```
Terrain memory: process physical 8.27 GiB, process commit 12.12 GiB (peak commit 12.12 GiB)
  | system headroom commit 2.77 GiB, physical 3.03 GiB
  | guard on, cut level 0, streaming MaxLOD 2, radius cut 0, reserve 768 MB
```

The same reserve feeds the watertight check's own edge table: its budget is `commit headroom −
max(256 MiB, MemoryGuardReserveMB)`, and it compares the *reserve* (estimate + 25 %) rather than the bare
estimate, because `Reserve()` is what commits the arrays. A pass that fits then reports what it really
cost (`SelfTest watertight edge table: reserved … used … arrays … GiB, process commit …, physical working
set … -> this pass stayed inside physical memory, against a model of 48.0 B/entry and a budget of … GiB`),
which is how the 48 B/entry model was measured to be 10-15 % optimistic (53-56 B per used entry, 42-45 B
per reserved entry). `MaxResidentChunks` is an independent ceiling that gates requests whatever the
headroom says. See `Configuration_Reference_en.md` §2 and §8 for the properties and the
`VoxelTerrain.MemoryStats / MemoryGuard / MemoryReserve` commands.

---

## 3. Generation cost (`UVoxelGenerator::GenerateChunk`)

Per chunk: **67 × 67 × 67 = 300 763** density evaluations (64³ interior + halo).

* `TexFbm2D` (height field) is evaluated **once per column**: 67 × 67 = 4 489 times.
* The cave mask uses one cheap `FMath::PerlinNoise3D` per voxel; the expensive 3D texture lookups
  (`TexFbm3D`, twice) run **only where the cave mask is active**.
* Output is an `int8` weight grid — no float storage.

CPU memory per resident chunk:

| Data | Size |
|---|---|
| voxel cache `FVoxelChunkData` (300 763 × `sizeof(FVoxel)` = 2 B) | ≈ 588 KB |
| `SurfaceGrid` (67² × 4 B) | ≈ 18 KB |
| mesh (`FVoxelMeshData`) | depends on surface area: positions 12 B + normals 12 B + UVs 8 B + vertex colour 4 B per vertex, 4 B per index |

A surface crossing a chunk typically produces tens of thousands of triangles; a fully empty or fully
solid chunk produces none (the mesher only emits crossed cells). Each resident chunk also adds about
48 B per vertex on the GPU (positions 12 + tangent/UV static VB 32 + colour 4) plus 4 B per index.
`FVoxelSceneProxy::GetMemoryFootprint()` reports the same total **minus the colour buffer** — it sums
`sizeof(*this)` + 12 B per position vertex + 32 B per static-VB vertex + 4 B per index.

---

## 4. Meshing (`FTransvoxelMesher`, Transvoxel regular cells)

* Every cell is classified, by the sign pattern of its 8 corner weights, into one of the 256
  `regularCellClass` entries of the MIT Transvoxel look-up tables
  (`Source/ThirdParty/Transvoxel/Transvoxel.h`); `regularVertexData` / `regularCellData` then give the
  edge/vertex configuration for that case. A full sweep visits `64³ = 262 144` cells and does a single
  table lookup per cell instead of case-by-case branching.
* Vertex positions are interpolated along the crossed edges from the two corner weights, and vertex
  colours come from `ComputeColor()` (biome/depth blend: forest / desert / soil / rock).
* **Normals are geometry based** (`VoxelTerrain.NormalSource`, default `0`). `ApplyFaceNormals`
  walks the finished index buffer and adds the plane normal of every triangle that uses a vertex,
  weighted by twice its area (the length of the cross product), then normalises the sum; a vertex
  whose triangles are all degenerate gets `(0,0,1)`. The weight is what stops a sliver triangle from
  tilting a vertex, and because the sum is a property of the shared vertex, a coarse chunk and the
  fine chunk stitched to it end up with the same normal on their common edge. `1`
  (`ApplyFlatFaceNormals`) splits every triangle into three vertices carrying that triangle's own
  normal: faceted shading, roughly three times the vertices (measured 3.00 vertices per triangle
  against 0.51 for the shared layout), and no smoothing across a seam. `2`
  restores the old behaviour, which sampled the density gradient at the vertex position — that value
  is quantised to the voxel lattice (six components per octave out of eight octaves), and the
  quantisation is what produced the bands on gentle slopes. `VoxelTerrain.NormalCheck` measures how
  far a stored normal is from the geometry that uses it (§8).
* Transition slabs add their own triangles and get their own normal range
  (`ApplyFaceNormals(Mesh, FirstIndexForNormals, FirstVertexForNormals)`), so the slab and the fine
  chunk it stitches to are shaded from the same geometry.
* Regular cells are generated for every chunk, and for `LOD > 0` chunks that have a finer resident
  neighbour the six transition slabs are generated too (`GenerateTransitionFace`, weights taken from
  the fine chunk through `FineFaces`), which is what keeps a coarse chunk and a fine chunk meeting on
  a shared edge. `VoxelTerrain.SelfTest` checks the result edge by edge.
* `GenerateRegularPartial` restricts the sweep to a cell range (`CellMin`…`CellMax`), so an edit of
  radius *r* rebuilds only the affected shell of that chunk rather than all 262 144 cells.

### Measured effect of the normal source

`VoxelTerrain.NormalCheck` on the shipped demo world, LOD ≤ 2, each run measuring every resident
chunk after `VoxelTerrain.SelfTest` had reported `RESULT WATERTIGHT`. The two runs streamed slightly
different resident sets (meshing speed differs), so the ratios matter more than the raw counts:

| | `2` density gradient (old) | `0` area-weighted face normals (default) |
|---|---|---|
| resident set measured | 488 / 459 / 605 chunks, 7.81 M vertices (taken before the streaming fixes, so only the ratios carry over) | 646 / 347 / 529 chunks, 14.81 M triangles, 7.65 M vertices |
| mean angle, vertex normal vs its own faces (LOD0 / LOD1 / LOD2) | 1.54 / 3.69 / 7.72 deg | 0.00 / 0.00 / 0.00 deg |
| vertices exactly equal to their own face average | 0.45 % | 99.99 % |
| chunks whose normals never matched their geometry at all | 636 (every chunk) | 0 |
| vertices more than 30° away from their own geometry | 93 187 | 1 |
| coplanar edge pairs whose two endpoint normals differ by ≥ 15° | 1 029 768 / 15 444 345 = 6.67 % | 625 075 / 15 562 340 = 4.02 % |
| normals whose components are lattice-quantised | 69 118 | 20 102 |
| verdict | `NORMALS DO NOT MATCH GEOMETRY` | `NORMALS ARE GEOMETRY-TRUE` |

The `0` column is the shipped regression run, `-ExecCmds="VoxelTerrain.AutoSelfTest 95 2 2 10 64,
VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185"` at the default radii — the last command is what
lets that run be scripted instead of killed from outside (Configuration_Reference_en.md §8) — which on the
same run reported `Volume overlap: none → RESULT CLEAN`, `RESULT WATERTIGHT` at LOD0 / LOD≤1 / LOD≤2 and
`NormalCheck memory: resident meshes=5324 verts=7651024 used 6.97 GiB physical, peak 11.53 GiB virtual`.
That memory line is the only figure in such a run that moves: re-running the same command line on the same
build (2026-12-06, `Saved/Logs/World_verify_64.log`) reproduced every other number of the run byte for
byte, while the reading itself came out 7.00 GiB physical / 11.51 GiB peak virtual.

`1` (`ApplyFlatFaceNormals`) was then measured on purpose, because it is the option that looks free and is
not. The geometry is untouched — same triangle counts, same internal edge counts, same `RESULT WATERTIGHT`
— but every triangle gets its own three vertices, so on a fixed 146-chunk LOD0 set the same 1 440 332
triangles went from 741 184 vertices to 4 320 996 (3.00 per triangle against 0.51) while the process went
from 2.76 GiB physical / 3.97 GiB peak virtual to 3.15 GiB / 4.54 GiB. At the shipped radii the mode-1 world
reached 9.66 GiB physical and 15.74 GiB peak virtual on a 16 GiB machine and could not allocate 49 KiB. Its
normals are still geometry-true; what changes is which column of `NormalCheck` is meaningful. Its
stored-normal step columns are zero there by construction (no vertex is shared by two faces, so no two
faces can disagree), while the pass also runs a geometric census that pairs triangle edges by bit-exact
endpoint position and buckets them by dihedral angle (`NormalCheck LOD2: shared edges (keyed on position
bits)=8 554 926  dihedral <5=4 805 151  5-15=2 793 410  >=15=956 365  mean=7.13 deg`), which is the column
to read for a faceted shading mode. Keep it as a shading choice, not as a default.

Why the bands go away: a gradient normal is an average of density samples taken one voxel apart, so its
components snap to a handful of lattice values and change in steps as the surface crosses a voxel
boundary — a smooth slope shaded in stripes, and edge pairs whose two sides disagree by ≥ 15°. A face
normal is the plane of the triangles themselves, so it cannot disagree with them (0.00 deg), and the
lattice-quantised population collapses to the ~20 k vertices that genuinely sit on a flat horizontal
surface, where the average of the planes *is* an axis direction.

The remaining 4.02 % is not a normal error and no normal source removes it: at voxel scale the surface
is a staircase, so the fan of triangles around one vertex and around its neighbour are different fans
and their averages differ. `2` produces 1.5 times as many of those edges as `0` because its normals
come from an eight-octave noise field instead of the local plane.

Note on the old numbers: this measurement used to compute `Cross(P1 - P0, P2 - P0)`, which points
*into* the solid, so every stored normal read as roughly 180° off — the gradient pass reported 139.83 /
143.46 / 147.23 deg for LOD0 / LOD1 / LOD2 while the surface itself looked merely flat. With the
winding fixed to `Cross(P2 - P0, P1 - P0)` the same meshes read the values in the table above.

---

## 5. Editing (`ApplyEdit`)

1. Search range: `Radius + 150 cm` (`Scale = VoxelSize · 1.5` is exactly the width of the SDF
   smoothing band).
2. Visit every LOD0 chunk overlapping that box; inside each chunk clamp the voxel range to the chunk.
3. Per voxel: compute `Dist` to the brush centre → SDF (`Dist - Radius` when adding, `Radius - Dist`
   when carving) → weight `clamp(SDF / 150, -1, 1) · 127`, then merge with the existing weight
   (`min` when adding, `max` when carving), so edits accumulate instead of overwriting.
4. Voxels within 2 sampling points of a chunk border also have their weights written into the
   **halo** of the neighbouring chunk — that is why chunk borders stay watertight after an edit.
5. Every dirtied chunk (and up to the 26 neighbours that received halo writes) goes into
   `TouchedChunks`, its version number is incremented, and it is re-meshed **synchronously on the game
   thread** with `GenerateRegularPartial`; bounds are recomputed and the render proxy plus the
   collision `ProceduralMeshComponent` section are updated in the same call.

Cost growth: the voxel work grows as `O((Radius + 150)³)`. With the demo setting `EditRadius = 150`
the search radius is 300 cm, i.e. about `7³ = 343` voxel samples per edit — cheap enough to hold the
mouse button down. A 600 cm brush searches 750 cm, about `17³ ≈ 4 900` samples, plus a noticeably
larger shell to re-mesh, so do not call it every frame from several sources.

### Measured cost of one edit

`VoxelTerrain.BenchEdit <radiusCm> <iterations> <delaySec>` carves and fills a sphere brush next to the view
target on a world that has already streamed in, and `FTransvoxelMesher::GetPartialTimings()` splits the time
between the filter plus re-mesh sweep and re-deriving the normals. 16 edits (8 carve + 8 fill) of radius
300 cm, the same spots and the same resident set in both columns:

| | `0` face normals | `1` flat face normals |
|---|---|---|
| partial re-mesh calls / cells swept | 30 / 59 520 | 30 / 59 520 |
| triangles kept / appended | 328 646 / 15 312 | 328 646 / 15 312 |
| vertices after the edits | 179 450 | 995 000 |
| filter + re-mesh sweep | 18.9 ms | 32.6 ms |
| re-deriving normals | 4.2 ms (18.3 % of the re-mesh) | 3.3 ms (9.2 %) |
| whole edit batch | 62.2 ms (3.9 ms per edit) | 185.4 ms (11.6 ms per edit) |

Read the last two rows together, because they are the whole point of measuring it this way. `1` re-shades
*less* — `ApplyFlatFaceNormals` only touches the triangles the sweep appended, while
`ApplyFaceNormals(InOut, 0, 0)` rewalks every triangle of every chunk the brush touched, which is where the
4.2 ms goes. And it is still three times more expensive per edit, because the mesh it has to keep is three
times the vertices: the sweep copies the triangles it is not rebuilding, and in the split layout those
copy three vertex records each. An edit on a mode-1 world costs like an edit on a world with three times as
much surface detail, which is also why a 600 cm brush (which kept 328 646 triangles out of ~1.5 M resident
here) is the case to watch, not the demo's 150 cm brush.

---

## 6. Collision pool

* `BeginPlay()` pre-warms **256** `UProceduralMeshComponent`s: `RF_Transient`, attached to the terrain
  component, `SetHiddenInGame(true)`, `SetVisibility(false)`, `ECC_WorldStatic`, blocking all channels,
  no overlap events, `bUseAsyncCooking = true`, `bUseComplexAsSimpleCollision = true`, initially
  `NoCollision`.
* `ProcessCollisionQueue()` (0.33 s ticker) releases proxies outside the `CollisionRadius` box and
  creates proxies for the resident chunks inside it, one `CreateMeshSection_LinearColor(0, …)` per
  chunk.
* Editing bypasses the queue: `ApplyEdit` refreshes the collision section of the affected chunks
  immediately, so you do not fall through a hole you just dug.
* When the pool runs dry `AcquireCollisionComponent()` returns `nullptr` — that chunk simply has no
  collision this round (it retries on the next tick). 256 entries cover `CollisionRadius` = (1,1,1)
  (27 chunks) with a very large margin.

Complex-as-simple collision means the physics scene cooks the raw triangle mesh: great for accurate
digging, but more expensive than a convex hull. Reduce `CollisionRadius` if you do not need collision
beyond a few metres.

---

## 7. Rendering

* The whole terrain has a single scene proxy: no per-chunk actors or components to register, no static
  mesh assets, no HLOD.
* One set per chunk: `FPositionVertexBuffer`, `FStaticMeshVertexBuffer` (1 UV set, tangents generated
  from the normals), `FColorVertexBuffer`, `FRawStaticIndexBuffer` (32-bit), `FLocalVertexFactory`.
* `GetDynamicMeshElements` emits one `FMeshBatch` per chunk per visible view; the shadow passes use the
  shadow-cull frustum for bounds culling, otherwise `View->ViewFrustum`.
* Relevance: dynamic + shadow + main pass + opaque; `bStaticRelevance = false`,
  `bCastStaticShadow = false`, `bCastDynamicShadow = true` — i.e. **no baked static lighting** on the
  terrain; use dynamic sky lighting or light types that support it.

---

## 8. Measuring it (do this before changing parameters)

| Question | Tool |
|---|---|
| Is the frame cost in generation, rendering or collision? | **Unreal Insights** (trace the game thread + `Async` threads), or `stat unit` + `stat scenerendering` |
| How many chunks are resident? | `UVoxelTerrainComponent::ChunkMeshes.Num()` — **C++ only**: that map has no `UPROPERTY`/`UFUNCTION`, so there is no Blueprint node for it. In a Blueprint `StreamTick` override keep your own counter, or add a `BlueprintCallable` accessor in a C++ subclass. |
| How much geometry per chunk? | `Mesh->Positions.Num() / Indices.Num()`; `FVoxelSceneProxy::GetMemoryFootprint()` |
| Render-thread cost | `ProfileGPU` on the terrain draw calls |
| Are the stored normals what the triangles say? | `VoxelTerrain.NormalCheck <maxLOD>`: mean angle between a vertex normal and the area-weighted average of its own faces, the fraction of edges whose two faces are coplanar but whose normals differ by ≥ 15°, and how many vertices equal their own face average (that last one says whether the geometry pass ran at all). Under `NormalSource 1` the shared-vertex columns are zero by construction, so read the geometric census instead: `shared edges (keyed on position bits)` with its dihedral buckets, which pairs triangles by bit-exact endpoint position and therefore works for every normal source |
| How much memory does a watertight pass itself need? | Its own log line: `SelfTest watertight edge table: reserved … entries, … used, arrays … GiB, process commit …, physical working set … -> this pass stayed inside physical memory, against a model of 48.0 B/entry and a budget of … GiB`, plus the `Terrain memory:` guard line for what streaming costs between passes |
| Cook / packaged behaviour | Cook a level containing the terrain and check `LogVoxelTerrain` for noise-texture format warnings |

Recommended first adjustments when the frame budget is tight: `LOD0RadiusChunksXY` 8 → 6,
`CollisionRadius` (1,1,1) → (1,1,0) or (0,0,0) (visual-only terrain), fewer `Octaves`,
`CaveThreshold = 1.0` to switch the cave path off entirely (it removes the 3D texture lookups).

---

## 9. Design notes you need when extending the plugin

* Chunk keys are LOD0 integer coordinates; `LOD` is part of the key, so a future LOD system can keep
  several resolutions for the same area at once, and the streaming code does use that: it requests
  LOD `0 … StreamingMaxLOD` (default 2). `VoxelLOD::MaxLOD` is 3, i.e. one level is defined but not
  streamed by default.
* `VoxelConfig::PaddedStride` (the ±1 halo) is what makes cross-border editing work *and* what makes
  the border mesh correct; if you write your own generator you must fill the halo, not just the 64³
  interior.
* `ChunkVersions` is the single source of truth for "this result is stale". Any custom async path you
  add should copy the pattern: capture the version at dispatch, drop the result if the version has
  moved on.
* Both pools (collision pool, HISM pool) are `UPROPERTY` arrays, so the components held in the pool are
  not collected by the GC.

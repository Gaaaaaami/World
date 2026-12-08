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
   pawn's chunk at that LOD and then grown to a multiple of `VoxelLOD::CoverageAlignment(LOD, …)` by
   `VoxelLOD::AlignWindowForCoverage` — two chunks per level below the outermost one, which is what ships
   now; §7 has the rule, the measurements and `VoxelTerrain.AlignPolicy`. The alignment is not cosmetic: coverage is decided in LOD0
   units, and a window bound that falls inside a coarser chunk leaves that chunk meshing the volume its
   own finer children mesh. Before this was fixed, `VoxelTerrain.OverlapCheck` counted 169 fully
   redundant and 201 partially overlapped chunks and `SelfTest` reported the resulting seams as
   cracks; with aligned windows every coarse chunk is either fully covered or fully outside, and the
   LOD0 window grows by at most `VoxelLOD::WindowAlign - 1` = 1 chunk per axis (the older rule, kept as
   `AlignPolicy 1`, grew it by up to `2^StreamingMaxLOD - 1`).
3. **Candidates**: per LOD window, every chunk that is neither resident nor already requested and is
   not fully covered by a finer window. A finer chunk whose coarser parent is already resident is
   requested before anything nearer, because it is the only thing that can release that parent.
4. **Budget**: the request gate is the **in-flight queue**, not a per-tick count. A window is offered
   whatever `MaxConcurrentChunkRequests` (default **64**) can still hold, less a reservation for the
   coarser windows that are still waiting for their turn. Every window also has a *floor* that scales with
   pawn speed — **12**, **24** above 2000 cm/s (`SpeedSq > 4 000 000`), **40** above 3162 cm/s
   (`SpeedSq > 10 000 000`), and never below 8 for a coarser shell — so a shell cannot be starved by LOD0.
   The floor is a guarantee, not a ceiling: a cold load asks for the whole queue, and a saturated pool
   answers by driving the queue headroom back to zero, which throttles the dispatch to exactly what the
   pool can finish. A coarse chunk whose finer neighbours are demanded by a window but not resident yet is
   not dispatched at all and is retried on the next tick: meshing a coarse face against geometry that does
   not exist yet produces a seam that is thrown away and rebuilt the moment the neighbour arrives.
   When the memory guard stops requests, nothing is dispatched at any LOD — the stop is absolute, floors
   included.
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

Consequence: a cold load is limited by the thread pool, not by a per-tick count. At the windows that were the
default when this was measured (`8/2`, shell 2, streaming MaxLOD 2 → 3200 LOD0 + 1168 LOD1 + 956 LOD2 = 5324
chunks, recorded under the older window rounding; the shipped rounding measures 1 944 + 1 325 + 956 = 4 225 at the
same radii) on an
8-core / 16-thread machine, `StreamDiag` reports LOD0 fully resident **15.2 s** after the first streaming
tick and the whole set at **20.3 s**, at 290-335 chunks/s with a 20-22 ms voxel pass and a ~4 ms mesh pass
per chunk. Measured A/B on the same build family, same map, same camera, with only the dispatch reverted
to a fixed per-tick budget: LOD0 at **45.5 s**, LOD1 at **50.6 s**, LOD2 at **60.7 s**, 78-132 chunks/s, and `Terrain memory:`
reading "in flight 0" at every report while a thousand chunks were still missing - the pool was starved by
the dispatch, not by the machine. Peak process commit was identical either way (6.92 GiB), so the faster
warm-up does not cost memory.

What a faster warm-up does **not** buy is frame rate. `StreamDiag fps` (the engine's own game-thread frame
counter, `GFrameCounter`, over the same report window) reads **122.5-123.0 fps** with all 5324 chunks
resident on the fixed-budget build and **123.0-125.1 fps** on this one: the settled frame rate is the same,
because the settled render content is the same. While loading, this build reads *lower* fps at an equal
resident chunk count (147.9 vs ~153 at 3200 chunks — interpolating the fixed-budget build's 155.3 at 3 019
and 150.7 at 3 552) because it keeps ~7 physical cores generating instead
of ~3 - and it spends 25 s less of the session in that state. The game thread was never the cost either:
`streaming scan+dispatch 1.03 ms` per 0.16 s tick is ~0.17 ms of a 120 fps frame, `chunk accept` is
0.01 ms/chunk and `collision queue` 0.01 ms/call.
`StreamDiag` (one set of lines every 5 s) prints each window, its alignment and its cell /
covered-by-finer / resident counts, one `window fully resident (N chunks) T s after the first streaming
tick` line per LOD, the per-stage worker costs, and the fps + chunks-completed line — read those first
when a check reports overlaps or a warm-up looks too slow.
If chunks flicker while a pawn moves back and forth across a chunk boundary, increase `UnloadDelay`.

A `StreamDiag coverage gaps` line measures what this section is about: how long a region the windows want
covered had nothing drawn in it, split by cause.

```
StreamDiag coverage gaps: 170 chunk(s) demanded before they existed (mean 266 ms, max 5 602 ms)
  | 70 chunk(s) had no geometry during a re-mesh (mean 222 ms, max 382 ms)
  | 0 chunk(s) re-meshed with the old mesh kept
  | open now: 16 demanded cell(s) without geometry of their own, 4 of them still covered by a
    coarser resident chunk, oldest 0.49 s
```

The first column is generation latency for a chunk that never existed (worker and queue cost, which the
plugin cannot make smaller than the work itself). The second is the part streaming controls: a chunk that
already had geometry and lost it while its replacement was being generated. The fourth column separates a
hole in the world from a region that is merely waiting to be refined — a demanded cell that a coarser
resident chunk still covers shows terrain.

### The re-mesh hole, and why the fix for it is shipped off

Re-meshing a chunk is a teardown. `RequeueChunk` releases the CPU mesh, the voxel cache, the transition mask,
the collision proxy and the render-thread chunk, and only then dispatches the replacement. For the duration of
that task the chunk is gone from the screen, and streaming has nothing to do about it: the chunk is wanted, it
was resident a moment ago, and it is empty. Measured while the view travelled one chunk every 5 s
(`VoxelTerrain.AutoMoveView 3200 0 0 20 14 5`, `Saved/Logs/watertight_inplace0.log`), every movement window tore
down 24–72 coarse chunks whose transition mask had just changed, and the census reported `24 chunk(s) had no
geometry during a re-mesh (mean 206 ms, max 248 ms)` and `70 chunk(s) … (mean 222 ms, max 382 ms)` — a quarter of
a second of hole per chunk, dozens of chunks per window, which is what a player sees as a chunk "going empty and
then being created".

`bReplaceChunkMeshInPlace` (`VoxelTerrain.RemeshInPlace [0|1]`) is the obvious answer and it does remove that
column: `RemeshResidentChunkInPlace` dispatches the replacement, records the key in `RemeshingChunks`, and
`OnChunkGenerated` swaps the mesh, the render entry and the collision bookkeeping in one step when the result
lands. The same movement run reports `0 chunk(s) had no geometry during a re-mesh` while `24`, `27`, `45 chunk(s)
re-meshed with the old mesh kept` shows the work still happening.

**It is shipped off, because in that same scenario it breaks watertightness instead.** With `NormalSource 3` and
12 movements (`Saved/Logs/diag_gate_mode1.log`, `VoxelTerrain.RemeshInPlace 1, VoxelTerrain.AutoMoveView 3200 0 0
20 12 5 0 1, VoxelTerrain.AutoSelfTest 95 1 2 10 64`): LOD≤1 `cracks=7835 overlaps=15`, LOD≤2 `cracks=15996
overlaps=34`, concentrated in 40 chunks — 33 of them with more than 100 problem edges, all LOD1 chunks carrying
`mask=0`, `mask=1` or `mask=2` — while `VoxelTerrain.RemeshInPlace 0` in the identical run is `RESULT WATERTIGHT`
at LOD0, LOD≤1 and LOD≤2 (`Saved/Logs/diag_gate_mode0.log`).

Three new censuses say what it is **not**, which is the useful part of this finding:

* **Not a stale transition mask.** `SelfTest mask agreement` compares every resident coarse mesh's stored mask
  with what its neighbours now require: `1590 coarse resident meshes all match their neighbours' mask` in the
  failing run. Nothing is waiting for a re-mesh the mask-change scan forgot to schedule.
* **Not stale voxel data.** Every accepted in-place re-mesh compares the freshly generated lattice with the one
  it replaced: across 500+ in-place re-meshes of that run the coverage line reads `0 of them changed the lattice
  a coarser chunk is meshed against` — regeneration is bitwise reproducible, so a coarse band above a re-meshed
  chunk is not reading samples that changed under it.
* **Not an unsettled streaming state.** The check reported `requested=0`, `unfilled window cells=0`,
  `pending-unload resident=0`, `resident outside its window=0`, and the preceding `StreamDiag churn` windows had
  `0 coarse chunk(s) re-meshed by a mask change`.

What is left is the uncomfortable one: with the old mesh kept, some coarse chunk ends up tessellated against a
finer neighbour it was not meshed against, and neither the mask nor the voxel data can see it. The teardown path
avoids it by construction — a chunk with a stale seam is not on screen while it is being fixed. So the shipped
default is the teardown path, and the watertight gate is what enforces that:

| | `RemeshInPlace 0` (shipped) | `RemeshInPlace 1` |
|---|---|---|
| Hole during a re-mesh | 24–72 chunks per 5 s window, 206–382 ms each | 0 |
| Watertight while the view moves | `RESULT WATERTIGHT` ×3 | `cracks=7835` (LOD≤1), `cracks=15996` (LOD≤2) |
| Volume overlap | `RESULT CLEAN` | `RESULT CLEAN` |

Whoever picks this up starts from those three censuses, not from the crack list: the seam that opens is one the
existing bookkeeping describes as correct, so the next question is what a kept mesh remembers that a mask and a
lattice do not.

What the teardown path cannot fix either is the first column. Filling a window that has nothing in it yet is
worker throughput: at the shipped windows a cold load takes `voxels 24–25 ms` plus `regular mesh 4–5 ms` per
chunk, so 1 850 chunks need ~5 s at LOD0/LOD1 and ~10 s at LOD2 (`window fully resident` 5.1 / 5.1 / 10.1 s), and
the census peaks at 250–260 demanded cells with nothing of their own drawn there. Making that faster means making
`UVoxelGenerator::GenerateChunk` cheaper, not re-ordering streaming.

One re-ordering was tried and measured, and is also shipped off: `bCoarseCoverFirst` (`VoxelTerrain.CoarseCoverFirst`)
lets a coarse chunk generate and mesh at once, band-less where its finer neighbours do not exist yet, instead
of waiting for the neighbour its transition band would be built against. On a cold load
(`Saved/Logs/coverfirst_0.log` / `coverfirst_1.log`) the peak of simultaneously empty demanded cells fell
from 252 to 174, but the warm-up did not get faster at all — `window fully resident` stayed 5.1 / 5.1 /
10.1 s, because the work simply moved into the queue (`queue` at LOD2 went 66.7 ms → 104.4 ms per chunk) —
while 198 coarse chunks had to be re-meshed that the wait avoids, and the `regular mesh` cost of the LOD2
window rose from 700 chunk-meshes to 713+117. Watertight and volume overlap stayed clean in both settings.
Coarse-first is therefore a coverage preference, not a speed win: it trades meshing that is thrown away for a
far region that is covered earlier.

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

### Welded face normals (`3`): the seam one chunk cannot close by itself

`0` averages the triangles that use a vertex. Inside one chunk mesh a boundary position is used twice:
the regular boundary layer writes it, and the chunk's own transition slab writes the same position
again — bitwise the same float, which is exactly what makes `VoxelTerrain.SelfTest` pass — and the two
sides then average two different fans of triangles. The geometry across a transition band is continuous
and the shading is not, which is the hard edge that band shows. `VoxelTerrain.NormalSource 3`
(`ApplyFaceNormalsWelded`) keeps the votes of `0` — the same accumulation helper, the same area weight,
the same `(0,0,1)` fallback for a vertex whose triangles are all degenerate — and afterwards gives
every slot of a position the sum of all of them.

What counts as the same position is the bit pattern of its three floats (`FVertexPosKey`,
`Source/VoxelTerrain/Public/VoxelVertexKey.h`, shared by the mesher, `SeamCheck` and `NormalCheck` so
all three mean the same thing). Two slots weld when their positions are equal in every bit. A position
that differs by one ulp is deliberately **not** welded: that is a crack, watertightness is measured in
exactly those bits, and a shading rule that quietly merged it would hide a geometry bug under smooth
lighting. `VoxelTerrain.NormalWeld` chooses how the groups are found (hash, or sort and scan the runs);
both accumulate in ascending vertex index because floating point addition is not associative and the
result must not depend on which method ran.

The pass runs once per chunk, after the last transition slab has been appended to the same vertex pool,
and over the surviving buffer in `GenerateRegularPartial` (an edit deletes triangles, so the normals the
generation passes stored are stale by then). It does not run per face: shading a face as it is generated
is what produced the disagreement in the first place. `GenerateRegular` therefore leaves the normals
alone in mode 3 rather than computing a set that the chunk-wide pass is about to replace.

Measured with the two settings alternating inside one session on the same resident chunk set
(`8 2 2` radii, `-ExecCmds="VoxelTerrain.AutoRebuildChunks 60 0 0, … 130 3 0, … 200 0 0, … 270 3 0,
… 340 0 0, … 410 3 0, VoxelTerrain.AutoSelfTest 470 1 2 10 64, VoxelTerrain.AutoSeamCheck 2 8,
VoxelTerrain.AutoQuit 520"`, `Saved/Logs/gate_final.log`):

| | `0` face normals (default) | `3` welded face normals |
|---|---|---|
| intra-chunk shared positions (LOD1 + LOD2) | 6 060, **0** bitwise identical, mean step 29.24°, max 129.15° | 7 214, **7 214** identical, mean 0.0000°, max 0.0000° |
| watertight internal edges, LOD0 / LOD≤1 / LOD≤2 | 2 158 256 / 5 069 949 / 10 656 151 | 2 158 256 / 5 069 949 / 10 656 151 (`Saved/Logs/seam_src3_hash.log`, same settled resident set) |
| meshing cost | 5.038 ms per chunk (regular + transition + uv) | 5.587 ms per chunk, **+10.90 %** |
| frame rate, settled windows | 144.8 fps | 144.2 fps, **−0.41 %** |
| terrain memory | CPU mesh 0.45 GiB, terrain total 1.00 GiB | CPU mesh 0.45 GiB, terrain total 1.00 GiB |
| cross-chunk shared vertices | mean 9.02°, 15.88 % ≥ 15° | mean 9.18°, 16.18 % ≥ 15° — unchanged, and that is a statement about the geometry |

The geometry column is the point of the exercise: the vertex counts, the index counts and the internal
edge counts of a chunk are not touched by mode 3, only `Normals`, and the watertight census comes out
with the same numbers it had before. The weld scratch is `static thread_local` per meshing thread
(a position→sum table sized by the largest chunk that thread has meshed, a few megabytes), so no state
is shared between chunks and the streaming path stays thread safe.

Why the cross-chunk column does not move, and why that is the honest result: `SeamCheck` reports the
dihedral angle of the two faces on a shared edge next to the normal step, and at an LOD interface the
two track each other almost exactly — at LOD2, slab against finer chunk, mean dihedral 24.10° against
mean normal step 25.86°, with 4 498 of 7 598 edges folded by ≥ 15°. Those are real creases in the
surface, caused by representing it once at 4× the cell size; a normal cannot remove a fold without
moving a vertex, which the watertight contract forbids. The population welding *could* still remove is
the `attribution` column `flat geometry with normals >= 15 deg apart`: 30 edges at LOD0, 362 at LOD1,
1 053 at LOD2 out of 112 057 cross-mesh edges — two same-LOD chunks each averaging only its own side of
the ring around a shared boundary vertex. Closing that needs a single-owner rule (one side computes the
seam vertex normal from the incident triangles of *both* sides and the other adopts the same number),
which means generating a vote-only shell of the neighbour's boundary cells inside a chunk that is not
the neighbour's owner; that is a meshing-cost decision on its own and is not part of this build. What
mode 3 fixes is the discontinuity that had no geometric cause: the one inside a chunk, between its
regular shell and its own transition slab, which is where the reported hard edge at the transition band
lives.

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

### The other half of an edit used to be the physics cook

The table above measures the *mesh*. What a click actually cost at the frame level was bigger, because
`ApplyEdit` also re-cooked the collision `ProceduralMeshComponent` section of every touched chunk, in the
click frame, with `UpdateMeshSection_LinearColor` on a `bUseComplexAsSimpleCollision` proxy — which recreates
the body's physics state rather than editing it in place. Four chunks was enough:

| 16 edits (8 carve + 8 fill) of radius 300 cm, same spots, same resident set | collision cooked inside `ApplyEdit` | collision cooked by the per-frame ticker |
|---|---|---|
| whole edit batch (wall clock) | 53.4 ms (3.3 ms per edit) | **20.6 ms (1.3 ms per edit)** |
| mesh part of that batch | 18.7 ms | 14.8 ms |
| worst frame in the batch, CSV profiler | 75.1 ms frame, 70.1 ms game thread | 35.1 ms frame, 35.7 ms game thread |
| collision, measured | ~31 ms per burst | 2.7 ms per burst, spread over 2 frames (0.7 ms per chunk) |

`VoxelTerrain.CollisionRebuildsPerTick [1-64]` (component property `CollisionRebuildsPerTick`, default 3) is
the knob: an edit marks the chunks it touched dirty, and `ProcessDirtyCollisionRebuilds()` — its own core
ticker, running every frame — re-cooks at most that many of them per frame, nearest the viewed pawn first,
until the set is empty. A chunk edited twice before its cook runs is cooked once, with the final mesh. A
chunk that streams out or leaves the collision radius before its cook runs is dropped from the set, and
`ProcessCollisionQueue()` builds it from the current mesh when it comes back. Chunk collision is section 0,
one section per chunk, so "re-cook this chunk's collision" is the whole unit of work.

The trade is honest: collision now lags the voxel data by up to `chunks_touched / CollisionRebuildsPerTick`
frames (with `(1,1,1)` collision and a 300 cm brush that is 2-3 frames). If your edits are followed
immediately by standing on what you just dug, raise the number; `64` is the old behaviour, everything cooked
in the click frame. `VoxelTerrain.EditStats` reports both halves: `EditDiag split (us total)` adds up what an
edit call itself spent, and the line under it reports what the click frame spent versus what the ticker picked
up (`VoxelTerrain.BenchEdit <r> <n> <delay> 1` is the same benchmark spread over frames instead of fired as one
burst, which is the rate a held mouse button edits at).

**Still open:** after the cook moved out of the click frame, a 16-edit burst still shows one ~30-35 ms
 game-thread frame in the CSV profiler (rows 35.1 / 32.1 ms above, both `RenderThreadTime` small). It is not
collision, not the re-mesh (14.8 ms spread over 30 chunk re-meshes), and not the coarse invalidation (1.4 ms,
0 chunks thrown away). It appears in the frames around the burst, i.e. in what the burst makes streaming do
next, and it is the next thing to instrument.

---

## 6. Collision pool

* `BeginPlay()` pre-warms **256** `UProceduralMeshComponent`s: `RF_Transient`, attached to the terrain
  component, `SetHiddenInGame(true)`, `SetVisibility(false)`, `ECC_WorldStatic`, blocking all channels,
  no overlap events, `bUseAsyncCooking = true`, `bUseComplexAsSimpleCollision = true`, initially
  `NoCollision`.
* `ProcessCollisionQueue()` (0.33 s ticker) releases proxies outside the `CollisionRadius` box and
  creates proxies for the resident chunks inside it, one `CreateMeshSection_LinearColor(0, …)` per
  chunk. The mesh it hands the component is a copy into two reused scratch arrays
  (`CollisionScratchVerts` / `CollisionScratchTris`), so the section rebuild allocates nothing.
* Editing does **not** cook collision in the click frame any more: `ApplyEdit` marks the touched chunks
  dirty and `ProcessDirtyCollisionRebuilds()` re-cooks `CollisionRebuildsPerTick` of them per frame
  (see §5 for the measured cost of both). The voxel data, the mesh and the render proxy are still updated
  in the click frame, so what you see is current; only the collider is a frame or two behind.
* When the pool runs dry `AcquireCollisionComponent()` creates one extra `RF_Transient` component on the
  spot and logs `AcquireCollisionComponent: pool exhausted (prewarmed …), created an extra component …`.
  It does not fail. 256 entries cover `CollisionRadius` = (1,1,1) (27 chunks) with a very large margin, so
  that warning means something else has gone wrong — usually a `CollisionRadius` that is far bigger than
  what the pre-warm was sized for.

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

### Draw volume: why moving down costs frames and moving sideways does not

The measured story, one map, one component, default streaming (`LOD0RadiusChunksXY` 8,
`LOD0RadiusChunksZ` 2, `LODShellChunks` 2, `StreamingMaxLOD` 2), the camera teleported 2 000 cm per
0.6 s (`VoxelTerrain.AutoMoveView 0 0 -2000 3 25 0.6 0`, `sweep 0` so terrain cannot stop the move):

| View | resident chunks | with geometry | resident triangles | CSV `RHI/PrimitivesDrawn` | `RHI/DrawCalls` | `DrawCall/Basepass` = `DrawCall/Prepass` | GPUTime | frame | `StreamDiag` fps |
|---|---|---|---|---|---|---|---|---|---|
| settled at the surface | 5 324 | 1 522 | 14.12 M | 10.9 M | 1 146 | 469 | 7.70 ms | 7.99 ms | 124-126 |
| descending, sparse windows | 807-1 889 | 173-465 | 1.3-3.4 M | — | — | — | — | — | 164-170 |
| settled 470 m down | 5 324 | 1 994-2 051 | 17.3-18.0 M | 14.0-16.3 M | 1 637-1 830 | 696-775 | 8.0-8.7 ms | 9.0-9.4 ms | **104-110** |
| same depth, then 60 m sideways | 5 324 | 2 051 | 18.03 M | 8.19 M | 832 | 309-314 | 7.33-7.37 ms | 7.61-7.65 ms | 131 |

Three things follow from that table, and they are the whole diagnosis of the vertical-movement drop:

1. **It is a draw-volume effect, not a streaming effect.** fps tracks the number of *resident triangles*
   the camera is carrying: 1.3-3.4 M → 164-170 fps, 14.1 M → 124-126, 17.3-18.0 M → 104-110. Going down
   raises the count because underground the terrain is all around the camera (cave ceilings, walls, floor,
   the surface above), so more of the resident set has a surface to draw: 1 522 chunks with geometry at the
   surface versus 1 994-2 051 at -470 m, in the *same* 5 324-chunk windows.
2. **It is the GPU, not the game thread.** In the deep windows `GameThreadTime` stays at 2.7-3.0 ms while
   `GPUTime` rises to 8.0-8.7 ms and `Exclusive/RenderThread/EventWait` rises from 1.6-1.8 ms to 4.0-4.7 ms
   — the render thread spending its time waiting for the GPU. Sideways movement at the same depth is
   cheaper (131 fps at the same 18.03 M resident) because only 8.19 M of it is on screen.
3. **The terrain pays for its triangles twice per frame.** `DrawCall/Prepass` equals `DrawCall/Basepass`
   and `RHI/PrimitivesDrawn` is roughly twice the drawn triangle count: a full depth prepass runs over the
   same geometry. `ShouldForceFullDepthPass()` (`Engine/Private/SceneRendering.cpp`) lists the project
   features that force it, and this project has Lumen enabled (`r.Lumen.DiffuseIndirect.Allow:1`,
   `r.LumenScene.SurfaceCache.*`), so the prepass is not the terrain's to give up: measured, neither
   `r.AmbientOcclusion.Compute 0` (125.1-125.2 fps) nor `r.HZBOcclusion 1` (124.5-124.7 fps, with
   `DrawCall/BeginOcclusionTests` staying at 0.00) changed anything. What does move the number is the
   resident triangle count itself.

`Terrain draw volume: N of M resident chunk(s) have geometry, X.XX M triangles (…)` in
`LogVoxelTerrain`, and the `resident … with geometry, … M triangles` tail of every `StreamDiag fps` line,
are what to watch when changing any of these knobs.

Measured radii, same descent to -470 m:

| `VoxelTerrain.StreamRadius XY Z shell` | resident chunks | with geometry | resident triangles | fps in the deep window |
|---|---|---|---|---|
| `8 2 2` (the default at the time) | 5 324 | 1 994-2 051 | 17.3-18.0 M | 104-110 |
| `8 1 2` | 3 924 | 1 716 | 15.09 M | 127.7 |
| `6 1 2` | 3 056 | 1 405 | 12.82 M | **127.5-127.9** (settled, 0 chunks arriving) |
| `4 1 4` | 6 658 | 3 490 | 33.46 M | 101-102 |
| `12 4 2` | 13 027 | 2 556 | 23.79 M | 101 |
| `5 1 2` | 2 664 | 1 012 | 9.49 M | 144 |

`LOD0RadiusChunksZ` is the cheap lever for a game that goes *down*: 2 → 1 keeps the horizontal detail you
look at and drops the vertical extent of the LOD0 window from ±12.8 m to ±6.4 m, which is 16 % fewer
resident triangles and ~20 fps more underground. Cutting `LOD0RadiusChunksXY` 8 → 6 as well buys the same
frame rate from 12.8 M resident triangles instead of 15.1 M.

Do not try to buy the view distance back with `LODShellChunks`: the `4 1 4` row shrinks the fine window to
4 chunks but grows every coarse ring, and the resident set ends up at 33.46 M triangles and 101 fps — worse
than the default. The shell is measured in that LOD's own chunk units, so one extra shell chunk at LOD2 is
eight chunks of base volume. `MaxStreamingRadiusChunks` (here 24) is the hard cap that keeps a large
`LODShellChunks` from turning into an infinite draw distance; `StreamingMaxLOD` never drops below
`MaxLOD - MaxStreamingRadiusChunks`, so the terrain always has a coarse shell beyond the fine window.

---

### Shrinking LOD0 and handing the outer rings to LOD1/LOD2 (what the shipped defaults are now)

The old defaults put a 512-768 m cube of 1 m voxels around the camera: detail the eye does not resolve, and the
largest term in the draw volume. The shipped defaults are now `LOD0RadiusChunksXY 4`, `LOD0RadiusChunksZ 1`,
`LODShellChunks 2`. What the shrink changes is the *number of fine chunks*, not the price of a chunk: an LOD-L
chunk is 2^L times wider and 2^L times coarser, so a chunk with geometry costs roughly the same triangles at
every LOD (`Terrain draw volume … triangles per chunk with geometry` reads 8 500-9 800 at every LOD).

Measured inside one session - `VoxelTerrain.AutoStreamRadius 8 2 2 60` switches the window 60 s into the same
run, so both halves share the process, the window focus state and the machine state - while walking at the
surface (`VoxelTerrain.AutoMoveView 3000 0 0 5 30 0.6 0 1`):

| window | resident chunks | with geometry | resident triangles | `StreamDiag` fps |
|---|---|---|---|---|
| `4 1 2`, the shipped default | 1 850 | 751 | 6.81 M | **150.1-152.5** |
| `8 2 2`, the old default | 5 324 | 1 752 | 15.84 M | 120-121 |

(The shipped-default row is the current build with the shipped alignment, `World_covfix_surface.log`, a sideways
surface walk `AutoMoveView 1200 600 0 12 20 4`; the same window measured 2 004 / 808 / 7.34 M / 145-147 fps under
`AlignPolicy 1`, the older rounding. The `8 2 2` row predates the alignment change and still reproduces with
`AlignPolicy 1`.)

The shipped window at depth, same build, settled `StreamDiag fps` windows after the movement stops: -1 600 m
(`AutoMoveView 0 0 -1600 6 100 0.5 0 0`, `World_covfix_412.log`) is 1 850 resident / 1 146 with geometry /
10.73 M triangles at **124.5-125.1 fps**, and -2 400 m (`AutoMoveView 0 0 -2400 6 100 0.5 0 0`,
`World_covfix_deep2400.log`) is 1 850 resident / 1 047 with geometry / 9.71 M triangles at **195.5-197.8 fps**.
Both are settled, both report 0 unfilled window cells and both pass `AutoSelfTest 2 2 10 64` WATERTIGHT at LOD0 /
LOD≤1 / LOD≤2. The two depths differ far more than their triangle counts do, because the draw volume is what the
view actually sees: -1 600 m ends inside a large open chamber, -2 400 m ends where the surrounding rock hides most
of the window. Compare the old default for the same kind of view: `8 2 2` at -470 m read 17.3-18.0 M triangles and
104-110 fps earlier in this section, so the shipped window is the same view class at roughly +20 % to +80 % frames.
(`AutoSelfTest` itself is a heavy diagnostic: the same run's fps drops to 77.7 and 2.8 in the two 5 s windows where
its edge tables are allocated. Those windows are the tool, not the terrain.)

Half the resident chunks and half the triangles for +21 % frame rate, in the same session. `4 1 3` (3 240
resident, 1 596 with geometry, 14.89 M triangles, 128-129 fps in its own session, 128 fps against that session's
`8 2 2` half at 17.30 M) is the preset that keeps the old outer reach; the watertight self-tests, `OverlapCheck`
and `AutoNormalCheck` (0.000 deg) pass for all three configurations.

`Terrain draw volume by LOD: LOD0: … ; LOD1: … ; LOD2: …` is the instrumentation that makes the trade visible.
At -470 m with `4 1 2` it reads LOD0 164 chunks / 1.24 M triangles, LOD1 288 / 2.05 M, LOD2 535 / 5.40 M; with
`4 1 3` it reads LOD0 112 / 0.83 M, LOD1 441 / 3.11 M, LOD2 1 043 / 10.95 M. The detail did not disappear, it
moved to a coarser lattice.

What the shrink gives up is outer reach. The LOD2 window of `4 1 2` covers −1 024 … +1 536 m along X/Y and
±1 024 m along Z, where `8 2 2` reached ≈ ±1 536 m; `4 1 3` covers ≈ ±1 536 m again while still dropping the LOD0
window from 3 200 cells to 576. Use `4 1 3` when view distance matters more than frame rate, `4 1 2` the other way
around, and `VoxelTerrain.AutoStreamRadius` instead of a second `-game` run whenever the two are being compared.

One correction to the descent table above, found by looking at what those runs actually show: a `sweep 0` descent
buries the view target - `VoxelTerrain.ProbeAt` reports `SOLID rock` at every step below Z = 0 on this map - and a
buried camera sees only back faces, so the window is empty while the renderer still submits 8.5 M primitives a
frame. The deep rows above are draw-volume numbers for that state: the resident-triangle conclusions hold, but
"what a player sees 470 m down" is a different measurement, and `VoxelTerrain.AutoMoveView` now keeps the view
target in air unless asked not to.

### Coverage alignment: two chunks per level, not 2^(MaxLOD-LOD)

`AlignWindowForCoverage` rounds a window bound so a coverage decision can never land strictly inside a coarser
chunk's child group `{2k, 2k+1}` (`VoxelLODUtil.h`, `CoverageAlignment`). Two per level is enough, because every
window is derived from the one below it by halving plus `LODShellChunks`. The rule this build shipped with until
now rounded by `2^(MaxLOD-LOD)` — `4 / 2 / 1` at `StreamingMaxLOD 2`, `8 / 4 / 2 / 1` at `MaxLOD 3` — which buys
the same property with resident chunks. `VoxelTerrain.AlignPolicy [0|1] [delaySec]` switches the rule (`0` is what
ships now, `1` keeps the old one for A/B); with no argument it logs the mode and the windows both rules would
build for the current view. The rounding uses the *effective* MaxLOD — after a memory-guard cut — so a level the
guard stopped streaming cannot leave its children rounded for it.

Alignment is only half of what the coverage rule needs. `BuildCoverageWindows` then calls `VoxelLOD::EnsureNestingMargin`,
which grows each coarser window until it keeps at least `MinNestingMarginChunks` (default 1) chunks of its own beyond
the footprint of the level below, and the `StreamDiag LOD<n>: window … nesting-margin=N` field reports what it computed
(`nesting-margin=2` at `8 2 2`, `1` at `4 1 1`). Why a margin is needed and alignment is not — that is the shell-1 story
later in this section.

One session, same descent (`VoxelTerrain.AutoMoveView 0 0 -1600 6 100 0.5 0 0`, view target at Z = -1 600 m, the
settled `StreamDiag fps` windows taken after the movement stops; `ab_newalign.csv` / `ab_oldalign.csv`):

| alignment rule | window | resident | with geometry | resident triangles | `StreamDiag` fps | CSV medians: FrameTime / GPUTime / DrawCalls / PrimitivesDrawn |
|---|---|---|---|---|---|---|
| mode 0, two per level | `4 1 2` maxLod 2 | 1 850 | 1 146 | 10.73 M | **124.6-125.8** | 7.97 / 7.66 ms / 966 / 1 528 171 |
| mode 1, `2^(MaxLOD-LOD)` | `4 1 2` maxLod 2 | 2 004 | 1 189 | 11.09 M | 123.5-124.0 | 8.08 / 7.58 ms / 853 / 1 301 129 |

At the regression preset (`8 2 2`, `VoxelTerrain.AutoSelfTest 95 2 2 10 64` + `AutoNormalCheck 2 8`, view target at
-1 600 m) the same switch removes a fifth of the resident set, and both halves stay watertight:
`World_next64_oldalign.log` (mode 1) is 5 324 resident — LOD0 646 chunks / 6.14 M triangles, LOD1 347 / 2.90 M,
LOD2 529 / 5.77 M — `RESULT CLEAN` plus WATERTIGHT at LOD0 / LOD≤1 / LOD≤2 with 9 201 020 / 13 555 247 /
22 199 875 internal edges; `World_next64_newalign.log` (mode 0) is 4 225 resident — LOD0 439 / 4.37 M, LOD1 404 /
3.34 M, LOD2 529 / 5.77 M — `RESULT CLEAN` plus WATERTIGHT with 6 544 233 / 11 556 293 / 20 200 921. LOD2 is
identical in both: what mode 0 gives up is the rounding of the fine window only — LOD0 `[-8..10) x [-8..10) x
[-2..4)` (1 944 cells) instead of `[-8..12) x [-8..12) x [-4..4)` (3 200 cells) — a smaller fine box with the
coarse shells where they were. Both report 0 unfilled window cells, 0 resident chunks outside their window,
`NormalCheck` 100.00 % GEOMETRY-TRUE and guard cut level 0. A travelling version of the mode-0 preset
(`VoxelTerrain.AutoMoveView 2400 1200 -1600 20 24 2.5 0 0` before the checks, `World_next_movedepth.log`) is also
`RESULT CLEAN` and WATERTIGHT twice over at 1 850 resident.

The frame-rate part is small (1-2 %) and it is draw volume, not streaming cost. In the settled windows the
streaming tests measure 0.25 ms per streaming tick for the transition-mask pass, 0.16-0.19 ms per
`UpdateStreamingWindowFootprint` call and 0.08-0.09 ms per tick for the unload scan, with 0 chunks churned per 5 s
window; `GameThreadTime` is 2.87 ms in both halves of the table above while `GPUTime`, `RHI/DrawCalls`,
`DrawCall/Basepass` and `RHI/PrimitivesDrawn` move with the resident set. What mode 0 buys is the same view for
less work: at the regression preset -20.6 % resident chunks and -9 % resident triangles.

The same session also shows where the rest of the frame is (`ab_winpolicy.csv`: `VoxelTerrain.AutoStreamRadius
4 1 1 56 3` switches the window 56 s into the run, after the descent stops):

| window | resident | with geometry | resident triangles | fps | FrameTime / GPUTime / DrawCalls / Basepass+Prepass submissions |
|---|---|---|---|---|---|
| `4 1 2` maxLod 2 | 1 850 | 1 063 | 9.60 M | 126.4-127.0 | 7.88 / 7.63 ms / 967 / 424 + 424 |
| `4 1 1` maxLod 3 | 1 050 | 565 | 7.13 M (LOD3 219 chunks, 4.17 M) | **143.2-144.4** | 6.91 / 6.68 ms / 485 / 193 + 193 |

Frame time follows `GPUTime` and the submission count one for one, while the streaming side of the two halves
costs the same. That second configuration is **not shippable** — see the shell-1 note below — but it is the number
that says how much of a frame is the terrain's own submissions.

### What did not work: the depth prepass, and what a level interface used to cost

**The depth prepass.** `r.EarlyZPass 0` in a `[Startup]` block of a `ConsoleVariables.ini` passed with
`-cvarsini=` (confirmed in the log: `LogConfig: Set CVar [[r.EarlyZPass:0]] … LastSetBy: ConsoleVariablesIni`)
changes nothing measurable: 124.9-125.0 fps settled, `FrameTime` 8.01 ms, and `DrawCall/Prepass` stays at 424
submissions a frame. Renderer cvars cannot be set from `-ExecCmds` (`r.EarlyZPass` answers `Cannot be changed at
runtime.`, an unknown name answers `r.<name> is not a console variable or command`), which is why these runs use
`-cvarsini=` or `-ini:`. The submission count does not move because of the engine, not the terrain:
`ShouldForceFullDepthPass` (`Engine/Source/Runtime/RenderCore/Private/RenderUtils.cpp`) returns true whenever
`r.Nanite` is on, which sets `bFullEarlyZPass` in `SceneVisibility.cpp` regardless of `r.EarlyZPass`, and
`ShouldRenderInDepthPass` (`FPrimitiveSceneProxy::ComputeViewRelevance`) is what puts a chunk into the depth pass
at all. Dropping Nanite and Virtual Textures as well (`r.Nanite 0 r.VirtualTextures 0`) reads 124.3 fps with
`GPUTime` 7.80 ms — the same frame time as the baseline. The prepass is not where the frames are.

**A `-ExecCmds` list is comma separated, not semicolon separated.** `-ExecCmds="A; B; C"` runs only `A`: the
semicolons stay inside the first command's argument text and nothing at all is logged about the rest, so a run that
was supposed to check and then quit streams forever, has to be killed from outside, and its verdict is lost - while
the log looks as if `VoxelTerrain.AutoSelfTest` and `VoxelTerrain.AutoQuit` had been deleted from the command line.
Write `-ExecCmds="A, B, C"`. Every scheduled command of the plugin prints its own acceptance line
(`AutoQuit: session ends in N s`, `AutoSelfTest …`, `AutoStreamRadius: … in N s`), so a scheduled step that printed
nothing was never executed.

**`LODShellChunks 1` underground.** Shell 1 is where the frame rate would be (821-830 resident, 3.2-3.4 M
triangles, 158-170 fps settled) and it is sound at the surface: `4 1 1 2` with the view target at Z ≈ 0 settles
completely — 0 unfilled window cells, 0 resident chunks outside a window, `RESULT CLEAN`, WATERTIGHT at LOD0 /
LOD≤1 / LOD≤2, 157.9-158.3 fps at 830 resident / 3.21 M triangles. Underground it breaks. The same `4 1 1 2` after
`AutoMoveView 0 0 -1600 …` leaves 9 LOD2 window cells (mode 0, `ab_shell1.log`) or 15 (mode 1,
`ab_shell1_oldalign.log`, 126 of the 141 cells it demands) that are neither resident, requested nor covered —
`requested=0`, and the `StreamDiag` LOD2 resident count frozen at 215 of the 224 cells the window demands 50 s
after the movement stops. `AutoSelfTest 90 1 2 10 64` then reports 2 310 cracks (mode 1: 811) with
`RESULT BROKEN (STREAMING NOT SETTLED)`, and they are open faces at the plane the missing coarse chunks should
close: the first problem edge is at (29 431, -19 150, -153 600) cm, on the top face of LOD0 chunk (4, -3, -25),
which is exactly the plane LOD2 chunk -6 of that column was asked to mesh. `maxLod 3` fails the same way
(`World_next64_maxlod3.log`: 6 unfilled cells at LOD2 and 4 at LOD3, 968 cracks at LOD≤2 and 2 496 at LOD≤3, while
LOD0 and LOD≤1 pass WATERTIGHT), and so did the runs recorded before this alignment change
(`World_lod3_small.log`, 5 774 cracks). Both alignment rules fail, so this is not the alignment change: it is a
stall in the coarse request path, and that part is now confirmed by experiment. `BuildChunkMeshJob` refuses to
dispatch a coarse chunk while a finer neighbour is missing (`!ChunkVoxelData.Contains(Fine[i]) &&
!ChunkMeshes.Contains(Fine[i]) && IsInStreamingWindow(Fine[i])`): that test is coverage-blind, so a finer cell that
Rule 2 will never fill — an even finer window covers it, so its voxel data is never generated — makes every coarse
chunk that touches it defer on every tick, forever. Adding `&& !VoxelLOD::IsCoveredByFiner(Fine[i], CachedWindows)`
clears the stall completely (`ab_shell1_covfix.log`): the same deep `4 1 1 2` run fills every window (LOD0 400 of 400
cells, LOD1 206 resident + 50 covered-by-finer, LOD2 224 of 224), reports 0 unfilled window cells and `requested=0`,
churns 0 chunks per window, and runs at 162.3-162.8 fps with 830 resident / 402 with geometry / 3.46 M triangles.
The shipped regression is byte-identical with that change in place (`World_next64_covfix.log`: 4 225 resident,
439 / 404 / 529 chunks with geometry, 6 544 233 / 11 556 293 / 20 200 921 internal edges, `RESULT CLEAN` plus
WATERTIGHT at LOD0 / LOD≤1 / LOD≤2, NormalCheck 4.45 %), so this wait was never what kept the shipped windows correct.

### What was wrong at a level interface: `LODShellChunks 1` and `StreamingMaxLOD 3`

Both are fixed, and the fix is a window rule, not a mesher change. The meshing gap above was the last symptom of two
stacked defects, and the log lines that recorded them are kept here because each one is what identified the layer.

**Defect 1: alignment could shift a window instead of growing it.** `AlignWindowForCoverage` rounded only the low
bound to `WindowAlign` and re-derived the high bound from an aligned *size*. At shell 1 that put the LOD1 window at
`[-3..3)`, exactly the plane the LOD0 window ends at, so every LOD1 chunk there had its footprint inside the LOD0
window and `IsCoveredByFiner` dropped it - the failing run prints `covered-by-finer=50` of its 256 LOD1 window cells.
Only growing both bounds fixes it: `[-4..4)` is aligned *and* leaves `[-4..-3)` free, which is where the LOD1 chunk
that must stitch against LOD0 chunk (-2, 1, -13) lives. `Tools/tv_lod_policy.py` grew both bounds all along, which is
why the offline model never reproduced this.

**Defect 2: alignment alone cannot guarantee that a level interface exists.** Coverage is decided by the *finer*
window, so an LOD-(L-1) chunk whose footprint lies inside the LOD-(L-2) window is dropped however its own window is
bounded. If the LOD-(L) window then ends at the same plane, the resident LOD-(L) chunk there has no LOD-(L-1)
neighbour for Rule 2 to find while chunks two levels finer sit directly across that face. `VoxelTerrain.AutoDumpPatch
-1 0 -6 2 4 0 1 0 1` proves it: all four LOD1 face neighbours of that LOD2 chunk are `MISSING`, and the run logs
`BuildFineFace failed (the mesher skips this face)` for a chunk with two of four missing - the whole face group is
skipped, which is also why 1 043 of that chunk's 4 096 boundary edges were simply unused rather than open.

**The rule that fixes both** is rule 8 of `VoxelLODUtil.h`: every coarser window keeps at least one whole chunk of its
own between itself and the footprint of the window of the level below, on all six sides. It is implemented as
`VoxelLOD::EnsureNestingMargin` (grow outward in alignment steps until the margin holds, then re-align) and
`UVoxelTerrainComponent::MinNestingMarginChunks` (default 1; `VoxelTerrain.NestingMargin 0` removes it for
measurement, and `2` reproduces the thickness a shell of 2 used to guarantee). `BuildCoverageWindows` aligns and then
enforces, in each LOD's own chunk units, and each `StreamDiag LOD<n>` line prints what it computed
(`nesting-margin=N`, plus a warning when it is 0) - that field is what flagged the broken frames before the rule existed.
Shell 2 already satisfies it, so nothing shipped changes: with the rule in place `8 2 2` measures byte-identical
(`margin_822.log`: 4 225 resident, 1 372 with geometry, 12.85 M triangles, 128.0-128.8 fps, internal edges
6 544 233 / 11 556 293 / 20 200 921, skipped boundary 8 460 / 12 836 / 24 022, `nesting-margin=2` at LOD1 and LOD2).

Measured with rule 8, deep view (`AutoStreamRadius 4 1 1 2`, `AutoMoveView 0 0 -1600 6 100 0.5 0 0`, checks after it
settles, `margin_shell1_deep.log`, `margin_lod3_deep.log`):

| window | resident | with geometry | triangles | settled fps | verdict |
|---|---|---|---|---|---|
| `4 1 2` shell 2, MaxLOD 2 | 1 850 | 1 146 | 10.73 M | 124.6-125.1 | CLEAN, WATERTIGHT LOD0 / ≤1 / ≤2 |
| `4 1 1` shell 1, MaxLOD 2 | 1 181 | 554 | 4.90 M | **148.9-149.9** | CLEAN, WATERTIGHT LOD0 / ≤1 / ≤2 |
| `4 1 1 2 3` shell 1, MaxLOD 3 | 1 517 | 879 | 10.36 M | 131.1-131.5 | CLEAN, WATERTIGHT LOD0 / ≤1 / ≤2 / ≤3 |

and at the surface (`AutoMoveView 1200 600 0 12 20 4`, `margin_shell1_surface2.log`, `margin_lod3_surface.log`):
`4 1 2` = 1 850 / 751 / 6.81 M / 154.2-154.5 fps; `4 1 1` = 1 110 / 440 / 3.90 M / **164.3 fps**; `4 1 1 2 3` =
1 110 / 545 / 6.02 M / 143.2-144.2 fps. Every one of those runs prints `Volume overlap: none … RESULT CLEAN`,
`RESULT WATERTIGHT` at every LOD below the streamed maximum, `RESULT NORMALS ARE GEOMETRY-TRUE`, 0 churn, and the
memory guard on at cut level 0 (peak commit 4.21-7.22 GiB against 5.88-8.15 GiB of headroom).

The frame *drops* move the same way, which is the half that matters for a descending camera. Counting only the
`StreamDiag fps` windows in which chunks were actually becoming resident during the descent (11 such windows in each
run): `4 1 2` reads 124.6 min / 132.8 mean / 140.0 max, `4 1 1` reads 152.2 / 160.3 / 173.3 — +21 % while streaming,
the same margin as the settled numbers.

**What shell 1 buys with those frames is view distance, and the docs should not pretend otherwise.** The coarsest
window sets the outer edge of the streamed region and the `StreamDiag` window lines give it exactly: `4 1 2` streams an
LOD2 window 10 chunks wide = 2 560 m across, `4 1 1` streams 8 LOD2 chunks = 2 048 m across, `8 2 2` streams 12 =
3 072 m across, while `4 1 1 2 3` streams 8 LOD3 chunks of 512 m = 4 096 m across. Shell 1 draws a fifth less world at
the same radii, which is why it is faster. The fourth LOD level puts the outer edge further out than shell 2 has ever
reached (4 096 m against 3 072 m for `8 2 2`) and pays for it in chunks - 1 517 resident and 131 fps deep, 143 fps at
the surface, i.e. not faster than shipping shell 2 at a shorter range. The shipping default therefore stays
`LODShellChunks 2`, and `LODShellChunks` is now what it should always have been: a cost and range knob, with
`MinNestingMarginChunks 1` as the watertightness contract. `StreamingMaxLOD 3` is no longer broken (§2.1 of
Troubleshooting); it is a second way to spend the same draw volume further out.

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
| How long does the terrain take to load, and where does the time go? | `StreamDiag` in `LogVoxelTerrain` (one set of lines every 5 s): one `StreamDiag LOD<n>: window fully resident (N chunks) T s after the first streaming tick` line per window, plus per window `chunks / queue / voxels / fine faces / regular mesh / transition mesh / uv+bounds / worker total / tri per chunk`, the game-thread line `streaming scan+dispatch ms per tick`, `collision queue ms per call`, `chunk accept ms per chunk`, and `StreamDiag fps: … fps over … s (… chunk(s) became resident in that window)`. `queue` is how long a dispatched chunk waited for a worker: a large `queue` means the pool is the limit (the machine is full — raising `MaxConcurrentChunkRequests` then only adds memory), while a `queue` near zero with a low chunk count means the dispatch is the limit |
| Does a faster warm-up raise the frame rate? | No, and `StreamDiag fps` is how to check it: measured on the shipped windows, the settled 5 324-chunk state runs **122.5-123.0 fps** under a fixed per-tick dispatch and **123.0-125.1 fps** under the queue-driven one — the same frame rate, because the render content is the same. During the load it reads *lower* at an equal chunk count (147.9 vs ~153 at 3200 resident, interpolating 155.3 at 3 019 and 150.7 at 3 552) because the worker pool is deliberately kept full; the saving is 25 s of wall-clock time spent in that state, not frames. If the frame budget is tight, the levers are the radii, the collision radius and the octave count — not the dispatch |
| Cook / packaged behaviour | Cook a level containing the terrain and check `LogVoxelTerrain` for noise-texture format warnings |
| Is a measured window trustworthy? | The streaming tick samples window focus, and an unfocused window really is throttled by the engine: `UEditorEngine::Tick` disables all viewport rendering when `!FApp::HasFocus()` and "Use Less CPU when in Background" (`EditorSettings`, `bThrottleCPUWhenNotForeground`, on by default) is set, and the game path has `t.IdleWhenNotForeground`. A `StreamDiag fps` line ending in `N of M streaming tick(s) in this window had no window focus` means the window manager, not the terrain, was in charge for part of that window - discard it, or check it against the frame times. The automated runs pass `-t.IdleWhenNotForeground=0` and `-ini:EditorSettings:[/Script/UnrealEd.EditorPerformanceSettings]:bThrottleCPUWhenNotForeground=False`; measured on this project, the flagged windows are the ones during a map load, when there is no window at all yet, and their frame rates are normal (162.8 / 161.2 / 150.5 fps while 1 366-1 512 chunks were arriving) |
| Is the vertical-movement drop streaming or drawing? | The `resident … with geometry, … M triangles` tail of `StreamDiag fps` plus the CSV profiler columns `RHI/PrimitivesDrawn`, `RHI/DrawCalls`, `DrawCall/Basepass`, `DrawCall/Prepass`, `GPUTime`, `Exclusive/RenderThread/EventWait`. If fps tracks resident triangles and `EventWait` is the largest render-thread stat, it is drawing (§7). If fps sags only in the windows where `… chunk(s) became resident` is large while the triangle count is flat, it is streaming |
| Is a movement test actually moving the camera? | `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delay] [repeat] [step] [sweep]`: `sweep 1` (default) uses `AddActorWorldOffset`, which terrain can stop, and the log then says `[BLOCKED: the move was stopped part way, the run is not measuring a travelling camera]`. `sweep 0` teleports (`ETeleportType::TeleportPhysics`) and is what to use for measuring a descent |
| Does editing hitch the frame? | `VoxelTerrain.EditStats` (`EditDiag` split, §5), `VoxelTerrain.BenchEdit <r> <n> <delay> 1` for the rate a held button edits at, `VoxelTerrain.CollisionRebuildsPerTick` to move the physics cook between the click frame and the following frames, and the CSV profiler for the frame itself (`GameThreadTime` spikes with a small `RenderThreadTime` are game-thread work; a large `Exclusive/RenderThread/EventWait` is the GPU) |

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

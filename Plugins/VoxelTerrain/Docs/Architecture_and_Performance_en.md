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
2. **Candidates**: every chunk inside `±LOD0RadiusChunksXY` (X, Y) and `±LOD0RadiusChunksZ` (Z) that
   is neither resident nor already requested. Resident chunks only refresh `ChunkLastActiveTime`.
3. **Budget**: `MaxRequestsPerTick` = **8**; **16** when the pawn speed is `> 2000 cm/s`
   (`SpeedSq > 4 000 000`); **24** when it is `> 3162 cm/s` (`SpeedSq > 10 000 000`). The distance
   sort only runs when there are more candidates than the budget, so the closest holes fill first.
4. **Unload**: a chunk is reclaimed when its centre is more than `(radius + 1)` chunks outside the
   load box on any axis **and** it has been idle for longer than `UnloadDelay` seconds. Reclaiming
   releases the CPU-side mesh, the voxel cache, the version entry, the requested flag, the collision
   proxy (returned to the pool) and, through `RemoveChunk_RenderThread`, the render-thread buffers.

Consequence of the fixed budget: after a teleport the terrain fills in **from the inside out** over a
few ticks (at most 24 chunks per 0.16 s). If chunks flicker while a pawn moves back and forth across
a chunk boundary, increase `UnloadDelay`.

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
* Vertex positions are interpolated along the crossed edges from the two corner weights, normals come
  from the density gradient, and vertex colours come from `ComputeColor()` (biome/depth blend:
  forest / desert / soil / rock).
* `GenerateRegularPartial` restricts the sweep to a cell range (`CellMin`…`CellMax`), so an edit of
  radius *r* rebuilds only the affected shell of that chunk rather than all 262 144 cells.
* **Only regular cells are generated.** The shipped code never calls the transition-cell tables, so
  there is no LOD stitching (see `Troubleshooting_and_Limitations_en.md`).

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
| Cook / packaged behaviour | Cook a level containing the terrain and check `LogVoxelTerrain` for noise-texture format warnings |

Recommended first adjustments when the frame budget is tight: `LOD0RadiusChunksXY` 8 → 6,
`CollisionRadius` (1,1,1) → (1,1,0) or (0,0,0) (visual-only terrain), fewer `Octaves`,
`CaveThreshold = 1.0` to switch the cave path off entirely (it removes the 3D texture lookups).

---

## 9. Design notes you need when extending the plugin

* Chunk keys are LOD0 integer coordinates; `LOD` is part of the key, so a future LOD system can keep
  several resolutions for the same area at once. The current streaming code always requests `LOD = 0`.
* `VoxelConfig::PaddedStride` (the ±1 halo) is what makes cross-border editing work *and* what makes
  the border mesh correct; if you write your own generator you must fill the halo, not just the 64³
  interior.
* `ChunkVersions` is the single source of truth for "this result is stale". Any custom async path you
  add should copy the pattern: capture the version at dispatch, drop the result if the version has
  moved on.
* Both pools (collision pool, HISM pool) are `UPROPERTY` arrays, so the components held in the pool are
  not collected by the GC.

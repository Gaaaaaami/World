# Configuration Reference

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

All defaults below are taken from the plugin source (UE 5.8). Every value can be changed in the
Details panel; `BlueprintReadWrite` is noted where available.

Units: **Unreal centimetres (cm)** everywhere unless stated otherwise.

---

## 1. Fixed world constants — `VoxelConfig` (`Source/VoxelTerrain/Public/VoxelTypes.h`)

```cpp
namespace VoxelConfig
{
    static constexpr int32 ChunkSize   = 64;      // voxels per chunk edge
    static constexpr int32 ChunkStride = 65;      // sampling points inside a chunk (ChunkSize + 1)
    static constexpr int32 PaddedStride= 67;      // ChunkStride + 2  (one voxel halo on each side)
    static constexpr int32 PaddedOffset= 1;       // index offset of the halo
    static constexpr float VoxelSize   = 100.f;   // cm per LOD0 voxel
}
```

Derived sizes (LOD 0):

| Quantity | Value |
|---|---|
| Voxel edge | 100 cm |
| Chunk edge | 64 × 100 cm = **6400 cm** (64 m) |
| Sampling points per chunk (with halo) | 67 × 67 × 67 |
| Chunk world origin of chunk `(x,y,z)` | `(x·6400, y·6400, z·6400)` cm |
| Voxel edge at LOD *n* | `100 · 2ⁿ` cm |

These are compile-time constants: changing them requires a recompile.

---

## 2. `UVoxelTerrainComponent` — component properties

| Property | Type | Default | Valid / recommended | Notes |
|---|---|---|---|---|
| `TerrainMaterial` | `UMaterialInterface` | `nullptr` | any surface material | Used by every chunk. If unset, `UMaterial::GetDefaultMaterial(MD_Surface)` is used. Report your material through `GetUsedMaterials()`. |
| `LOD0RadiusChunksXY` | `int32` | `4` | 2 … 16 | Load radius around the pawn in **chunks** (square footprint, X and Y). 4 is the measured default: 8 meant 512-768 m of 1 m voxels and was the largest term in the draw volume; the area outside this window is covered by LOD1/LOD2 (Architecture §7 has the measured `8 2 2` / `4 1 2` / `4 1 3` comparison). |
| `LOD0RadiusChunksZ` | `int32` | `1` | 1 … 6 | Vertical load radius in chunks. 1 is the measured default and is what fixes the frame rate drop when the camera goes down: a 2-chunk slab put the most expensive chunks exactly where underground the draw volume is worst. |
| `LODShellChunks` | `int32` | `2` | 1 … 8 | Extra thickness added at each LOD window, in that window's own chunk units (`BuildLODWindows` halves the window below and adds this). It is the outer-range knob, not a watertightness knob: `4 1 2` streams a coarsest window 10 chunks wide (2 560 m across), `4 1 1` streams 8 (2 048 m) and measures 164.3 fps at the surface against 154.2-154.5, `4 1 4` streams 14 and measures 33.46 M resident triangles at 101 fps. Watertightness is guaranteed by `MinNestingMarginChunks`; shell 1 is now watertight and simply sees less (Architecture §7, Troubleshooting §2.1). |
| `MinNestingMarginChunks` | `int32` | `1` | 0 … 4 | How many chunks of its own a LOD window must keep between itself and the footprint of the window of the level below, on all six sides (`VoxelLOD::EnsureNestingMargin`, rule 8 of `VoxelLODUtil.h`). 1 is the minimum that guarantees a resident LOD-L chunk has an LOD-(L-1) neighbour to stitch a transition face against, because coverage is decided by the finer window: without the margin a coarse chunk can sit directly against geometry two levels finer, `ComputeTransitionMask` finds no loaded face neighbour, and the coarse side either meshes flat or skips the whole face group. 0 aligns windows without growing them for margin and exists only to measure that difference (`VoxelTerrain.NestingMargin 0`); shipped shell 2 already measures `nesting-margin=2`, so the default changes nothing that shipped before. |
| `UnloadDelay` | `float` | `2.0` | 0.5 … 10 s | Grace period a chunk must stay outside the unload radius before it is evicted. |
| `bGenerateCollision` | `bool` | `true` | — | Master switch of the collision pool. Turning it off releases all collision proxies. |
| `CollisionRadius` | `FIntVector` | `(1,1,1)` | (0,0,0) … (3,3,3) | Half-extent, in chunks, of the box around the pawn that stays collidable. |
| `CollisionRebuildsPerTick` | `int32` | `3` | 1 … 64 | How many chunks an edit is allowed to re-cook collision for per frame. An edit only marks the chunks it touched dirty; `ProcessDirtyCollisionRebuilds()` (its own core ticker, one slice per frame) re-cooks this many, nearest the viewed pawn first. `1-2` spreads the cook over the most frames, `64` is the old behaviour of cooking everything in the click frame. Collision then lags the voxel data by up to `chunks_touched / CollisionRebuildsPerTick` frames. See Architecture §5 for the measured trade. |
| `bStreamingMemoryGuard` | `bool` | `true` | on, except for a fixed-set regression baseline | Every `StreamTick` reads what the OS still has to give (`FPlatformMemory::GetStats`) and, when the **commit** headroom falls under `MemoryGuardReserveMB`, streams at a smaller setting instead of asking for more chunks: outermost LOD shell first, then the next, and only after every shell is gone the window radii; what it gives up is reclaimed immediately, skipping `UnloadDelay`. Without it, a world that does not fit dies in `FMemory::Malloc` ("Ran out of memory allocating N bytes") usually on the render thread while a chunk's vertex buffer is being created. Turn it off only to reproduce a fixed resident set. |
| `MemoryGuardReserveMB` | `int32` | `768` | 128 … 16384 MB | Commit (MB) the guard insists on leaving unspent after the terrain has taken what it wants: the editor, the renderer, collision cooking, the transient spike of a chunk generation and a diagnostic pass all live inside this reserve (`VoxelTerrain.AutoSelfTest` at the shipped windows holds ~22 million edge records). The watertight check takes its own safety margin from the same number. Compare against `VoxelTerrain.MemoryStats`; change at runtime with `VoxelTerrain.MemoryReserve`. |
| `MaxResidentChunks` | `int32` | `0` | 0 = no ceiling | Hard ceiling on resident chunks, independent of what the system reports. One LOD0 chunk costs its voxel cache (`300 763 × sizeof(FVoxel)`), 18 KB of surface grid, its CPU-side mesh and a GPU copy of it. |
| `MaxConcurrentChunkRequests` | `int32` | `64` | 8 … 128 on an 8-core machine | How many chunk generation tasks may be in flight at once. Every one holds a `300 763`-sample voxel grid, the mesh being built on it and shared references to the finer chunks it matches seams against, so this is the transient spike on top of the resident set — and it is also the valve that decides **how fast a cold terrain loads**: each streaming tick dispatches whatever this queue can still hold, so a bigger cap feeds more cores (measure the warm-up with the `window fully resident` `StreamDiag` lines before raising it), while a saturated pool simply keeps the queue full and the rate unchanged. |
| `bReplaceChunkMeshInPlace` | `bool` | `false` | off until its seam problem is solved | Keep a chunk's current mesh on screen while its replacement is generated, instead of dropping the chunk first. Re-meshing a resident chunk (a transition mask that changed because a finer neighbour arrived or was unloaded) tears its geometry down for the whole duration of the worker task — measured at 206–382 ms of hole per chunk, 24–72 chunks per 5 s window while the view travelled. Switching this on makes that column 0 while the same re-meshes still run. **But the same moving-view run then fails the watertight gate**: `cracks=7835 overlaps=15` at LOD≤1 and `cracks=15996 overlaps=34` at LOD≤2 over 40 LOD1 chunks, where the teardown path is `RESULT WATERTIGHT` three times. The two explanations that would make it safe are measured out — the stored transition masks all agree with their neighbours, and every in-place re-mesh regenerates its voxel lattice bitwise identically (`SelfTest mask agreement`, the `StreamDiag coverage gaps` lattice column). Architecture_and_Performance §2 has both runs and the censuses. A/B it live with `VoxelTerrain.RemeshInPlace`. |
| `bCoarseCoverFirst` | `bool` | `false` | off unless the far region appearing late is the problem you are fixing | Let a coarse chunk generate and mesh at once, band-less where its finer neighbours do not exist yet, and re-mesh it in place when they land, instead of holding it back until the neighbour its transition band would be built against is resident. Measured on a cold load: simultaneously empty window cells peaked at 174 instead of 252, but warm-up did not get faster (`window fully resident` stayed 5.1 / 5.1 / 10.1 s, because the work moved into the queue: LOD2 `queue` 66.7 → 104.4 ms per chunk) and 198 coarse chunks had to be re-meshed that the wait avoids. It is a coverage preference, not a speed win. A/B it with `VoxelTerrain.CoarseCoverFirst`. |
| `NoiseLayers` | `TArray<FVoxelNoiseLayerInfo>` | empty | 1 … 4 layers | 2D height noise (section 4). |
| `NoiseLayers3D` | `TArray<FVoxelNoiseLayer3DInfo>` | empty | 0 … 2 layers | 3D volume noise, used by the cave system (section 4). |
| `BiomeTexture` | `UTexture2D` | `nullptr` | square, R channel = biome id | Vegetation biome map (experimental, see limitations). |
| `VegetationConfigs` | `TArray<FVoxelVegetationConfig>` | empty | — | Vegetation rules (experimental). |
| `VoxelGeneratorClass` | `TSubclassOf<UVoxelGenerator>` | `UVoxelGenerator` | any subclass | Class instantiated in `BeginPlay()`; swap it to plug in your own generator. `EditAnywhere`, `BlueprintReadWrite`, `AllowPrivateAccess`. |

Streaming cost grows with the volume of the load box: the candidate scan visits
`(2·XY + 1)² · (2·Z + 1)` chunks — `8/2` → `17·17·5 = 1445`, `14/4` → `29·29·9 = 7599`.
The per-tick request floor is 12 / 24 / 40 depending on pawn speed (see
`Architecture_and_Performance_en.md` §2), but it is a floor: what a tick actually dispatches is what
`MaxConcurrentChunkRequests` can still hold. A larger radius therefore mainly means a longer warm-up and
more resident chunks, not a bigger frame spike.

---

## 3. `FVoxelGeneratorSettings` — `VoxelGenerator.Settings` on the component

Access: the generator instance (`VoxelGenerator`) is private and created in `BeginPlay()` from
`VoxelGeneratorClass`, so `Settings` is edited through the **class defaults of the generator class**:

1. Create a subclass of `UVoxelGenerator` (it is `Blueprintable`, `BlueprintType`).
2. Set the values in the subclass's **Class Defaults** (Blueprint) or constructor (C++).
3. Set `VoxelGeneratorClass` on the terrain component to that subclass.

A Blueprint subclass can only change `Settings`; the noise functions
(`SampleDensityWithSurface`, `Fbm`, `Fbm2D`, `TexFbm2D`, `TexFbm3D`) are plain C++ `virtual`
methods and must be overridden in a C++ subclass (they are called per voxel, which is why they are
not `BlueprintNativeEvent`).

| Property | Type | Default | Meaning |
|---|---|---|---|
| `BaseWorldZ` | `float` | `1600` | World Z of the mean terrain surface, cm. |
| `HillHeight` | `float` | `2000` | Amplitude of the 2D surface noise, cm. Surface ranges `BaseWorldZ ± HillHeight`. |
| `NoiseFreq` | `float` | `0.00035` | Base frequency in 1/cm. Feature size ≈ `1 / NoiseFreq` ≈ 2857 cm. Also scales the cave noise (`NoiseFreq · 0.7`) and cave mask (`NoiseFreq · 0.25`). |
| `Octaves` | `int32` | `5` | Number of fractal Brownian motion octaves (fallback path and cave noise). |
| `Lacunarity` | `float` | `2.0` | Frequency multiplier per octave. |
| `Persistence` | `float` | `0.5` | Amplitude multiplier per octave. |
| `Seed` | `int32` | `1337` | Integer seed; converted to a Perlin offset `(Seed·13.37, Seed·7.77, Seed·3.21)`. |
| `CaveStrength` | `float` | `600` | Vertical offset applied to the cave erosion term (how deep caves may cut). |
| `CaveThreshold` | `float` | `0.15` | Cave mask threshold, in noise units `[-1, 1]`. Lower = more cave volume; `1.0` disables caves. |

### How density is computed (`UVoxelGenerator::GenerateChunk`)

```
SurfaceNoise(X,Y) = TexFbm2D(X,Y)                       // in [-1, 1]
SurfaceZ(X,Y)     = BaseWorldZ + SurfaceNoise * HillHeight

density(P)        = SurfaceZ - P.Z                       // > 0 below the surface
caveMask(P)       = smoothstep(CaveThreshold, ±0.1, PerlinNoise3D(P * NoiseFreq * 0.25))
caveDensity(P)    = smoothMax(|A| - r, |B| - r, 0.05) * (1 / (NoiseFreq*0.7)) * 1.2
                    A = TexFbm3D(P * NoiseFreq*0.7), B = TexFbm3D(A + (317,173,97))
                    r = 0.15 * caveMask(P)
density(P)        = min(density(P), caveDensity(P))      // caves erode, only where the mask is on

weight(P)         = clamp(-(density(P)) / 150, -1, 1) * 127   -> int8
```

* `weight < 0`  → **solid** voxel (`FVoxel::IsSolid()`).
* `weight >= 0` → air.
* 150 cm is the fixed distance over which the density ramps from surface to fully solid.

The 2D surface noise is evaluated **once per (x, y) column**, the 3D cave noise twice per voxel
only where the mask is active — that is what keeps a 67³ chunk cheap.

---

## 4. Noise layers

### `FVoxelNoiseLayerInfo` (2D)

| Property | Type | Default | Notes |
|---|---|---|---|
| `Texture` | `TObjectPtr<UTexture2D>` | `nullptr` | Must be **square** and **at least 4×4**. Demo asset: `/VoxelTerrain/Textures/T_Perlin_Mask`. |
| `Frequency` | `float` | `1.0` | Multiplier of the layer's sampling frequency. |
| `Amplitude` | `float` | `1.0` | Weight of the layer in the average. |
| `Offset` | `FVector2D` | `(0,0)` | Texel offset before sampling; use it to de-correlate two layers of the same texture. |

Sampling (per layer): `UV = WorldXY · NoiseFreq · 0.015 · Frequency · Size + Offset`, bilinear with
tiling wrap, result remapped `0..1 → -1..1`, then averaged over all layers by their amplitudes.

### `FVoxelNoiseLayer3DInfo` (volume)

| Property | Type | Default | Notes |
|---|---|---|---|
| `Texture` | `TObjectPtr<UVolumeTexture>` | `nullptr` | Must be **cubic** (`SizeX == SizeY == SizeZ`) and at least 4³. Demo asset: `/VoxelTerrain/Textures/VT_PerlinWorley_Balanced`. |
| `Frequency` | `float` | `1.0` | Sampling frequency multiplier (note: the 3D path uses the fixed base scale `0.015`, not `NoiseFreq`). |
| `Amplitude` | `float` | `1.0` | Layer weight. |
| `Offset` | `FVector` | `(0,0,0)` | Texel offset. |

### Texture import requirements (important for packaged builds)

The plugin reads the noise texture on the **CPU**:

* Editor build: `UTexture2D::Source.GetMipImage()` (`ERawImageFormat::G8`, `BGRA8`, or a
  `CopyTo(BGRA8, Linear)` fallback).
* Packaged build: `UTexture2D::GetPlatformData()->Mips[0]` — only `PF_G8`, `PF_B8G8R8A8` and
  `PF_R8G8B8A8` are readable. A lossy-compressed texture (BC format) is skipped with a
  `LogVoxelTerrain` warning.

Therefore, for noise/biome textures:

1. **Compression Settings:** `TC_Grayscale` or `TC_UNORM` (no BC compression).
2. **sRGB:** either state is fine — the plugin linearises (`SRGBToLinear`) exactly when the texture
   is flagged sRGB, so editor and packaged results match.
3. Size: power of two, square (2D) or cubic (volume), 4 up to 512 recommended; larger textures only
   cost memory because only mip 0 is read.
4. If a texture is skipped, the generator falls back to `FMath::PerlinNoise2D/3D` fractal noise for
   that layer, so terrain still appears but looks different.
5. **Gotcha — more than one terrain component in the same level:** the extracted layer data is stored
   in `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D`, which are **static** (process-wide).
   Every `UVoxelTerrainComponent::BeginPlay` replaces them with its own `NoiseLayers` / `NoiseLayers3D`,
   so the component that initialises last decides the noise data used by **all** terrains in the level.
   Give each terrain the same noise setup, or put them in separate levels.

### `VOXEL_USE_NOISE_TEXTURE`

Defined in `Source/VoxelTerrain/Public/VoxelGenerator.h`:

```cpp
#ifndef VOXEL_USE_NOISE_TEXTURE
#define VOXEL_USE_NOISE_TEXTURE 1   // 1 = use the texture layers, 0 = pure Perlin fBm fallback
#endif
```

Set it to `0` (or define it project-wide) to run the plugin without any noise texture — handy to
compare your textures against procedural noise.

---

## 5. `FVoxelVegetationConfig` (experimental — see limitations)

| Property | Type | Default | Notes |
|---|---|---|---|
| `MinID` / `MaxID` | `float` | `0` / `130` | Inclusive biome-id range (decoded from the R channel of `BiomeTexture`) in which this species may spawn. Several configs may share a range to mix species. |
| `Mesh` | `TObjectPtr<UStaticMesh>` | `nullptr` | Mesh instanced through a `UHierarchicalInstancedStaticMeshComponent`. |
| `Density` | `float` | `0.05` | 0..1 probability test per candidate vertex (deterministic hash, so it is stable across reloads). |
| `PlaceRadius` | `float` | `100` | Minimum distance between two instances, cm. |
| `MinScale` / `MaxScale` | `float` | `0.8` / `1.2` | Uniform random scale range per instance. |

Scatter rules: only upward-facing mesh vertices are candidates; the biome texture is sampled
bilinearly at the vertex XY over the world extent it is stretched to; overlap rejection uses a
200-unit spatial hash grid.

---

## 6. `AVoxelInteractionActor` properties

| Property | Type | Default | Notes |
|---|---|---|---|
| `MaxTraceDistance` | `float` | `1000` | Camera line-trace length, cm. |
| `EditRadius` | `float` | `150` | Brush radius, cm. |
| `EditCooldown` | `float` | `0.1` | Minimum seconds between edits while a mouse button is held. |

All three are `EditAnywhere` **and** `BlueprintReadWrite`, in the **Voxel Interaction** category.

---

## 7. Recommended presets

| Use case | Radius XY / Z | Collision radius | HillHeight | NoiseFreq | CaveThreshold |
|---|---|---|---|---|---|
| Walkable demo | 8 / 2 | (1,1,1) | 2000 | 0.00035 | 0.15 |
| Fly-through / large scale | 14 / 4 | (2,2,2) | 6000 | 0.00012 | 0.30 |
| Cave-focused | 8 / 3 | (1,1,1) | 1200 | 0.00035 | 0.05 |
| No caves (pure heightmap) | 8 / 2 | (1,1,1) | 2000 | 0.00035 | 1.0 |

---

## 8. Console variables and console commands

Nothing here changes world data or needs to be set in a shipped game; they exist so shading, LOD
stitching and streaming can be measured and A/B-compared while developing. Names are exact as of the
shipped UE 5.8 build (`Source/VoxelTerrain/Private/VoxelTerrainComponent.cpp`,
`TransvoxelMesher.cpp`).

| Name | Kind | What it does |
|---|---|---|
| `VoxelTerrain.NormalSource` | console variable, `int32`, default `0` | Which normals a **newly meshed** chunk stores: `0` = area-weighted face normals, `1` = one normal per triangle (the vertices are split, faceted shading, about three times the vertices), `2` = the old density-gradient normals, kept only for A/B comparison, `3` = the same area-weighted face normals as `0`, but welded across the duplicate positions one chunk mesh contains (see `VoxelTerrain.NormalWeld` and Architecture_and_Performance §4). Set it in the console (`VoxelTerrain.NormalSource 2`) or on the command line (`-VoxelTerrain.NormalSource=2`). Chunk meshes that are already resident keep the normals they were built with — run `VoxelTerrain.RebuildChunks` after changing it. |
| `VoxelTerrain.NormalWeld` | console variable, `int32`, default `0` | Only read by `NormalSource 3`: `0` = hash the duplicate positions into groups, `1` = sort the vertex slots by position key and weld the runs, `2` = choose. Both methods accumulate in ascending vertex order and write one float to every slot of a position, so the two are interchangeable and a normal does not depend on which one ran; the choice is about allocation pattern, not result. On alternating phases of one session (`Saved/Logs/gate_weld_ab.log`) the two measured the same: `5.38` ms per chunk hashed against `5.38` ms sorted, and both ended with `intra-chunk ... bitwise-identical=6053 of 6053, max step 0.0000 deg`. |
| `VoxelTerrain.RebuildChunks` | console command | Drops and re-requests every resident chunk mesh of every `UVoxelTerrainComponent` in the world, so a `NormalSource` change (or any mesher change) is visible without restarting. Streaming refills the meshes over the next few ticks. A chunk that is currently being generated cannot be re-requested, and a coarse chunk whose finer voxel sources are not resident keeps its mesh instead of opening a hole; `RebuildChunks` re-attempts exactly those chunks every 2 s (up to 5 passes) and says so on the way — the line to look for is `RebuildChunks: every resident chunk is now meshed under normal source N`, which is what makes a comparison of two normal sources a comparison of two complete resident sets. |
| `VoxelTerrain.AutoRebuildChunks [delaySec] [normalSource] [weldMethod]` | console command | The same rebuild, scheduled, optionally switching `VoxelTerrain.NormalSource` and `VoxelTerrain.NormalWeld` first (`-1` leaves a setting alone). Put several of them on one `-ExecCmds=` line and one process measures one mesher setting after another on the same resident chunk set, which is how the cost of `NormalSource 3` was measured: alternating the two settings removes the drift a warm-up, an allocator or a different resident set would otherwise be charged to the mesher. |
| `VoxelTerrain.StreamRadius <xyChunks> [zChunks] [shell] [maxLod]` | console command | Changes `LOD0RadiusChunksXY` / `LOD0RadiusChunksZ` / `LODShellChunks` on every `UVoxelTerrainComponent` at runtime; when the fourth argument is given it also sets `StreamingMaxLOD`. Handy for measuring the streaming cost and for testing odd radii, which are the case the LOD window alignment exists to handle. `maxLod 3` (streaming to `VoxelLOD::MaxLOD`) is supported since the nesting-margin rule: `4 1 1 2 3` is watertight at all four LODs, reaches 4 096 m across, and costs 1 517 resident chunks and 131 fps deep (Troubleshooting §2.1, Architecture §7). |
| `VoxelTerrain.SelfTest [maxLod] [detail] [quantum]` | console command | Manifold / watertight check of the resident meshes: shared edges carry the same number of triangles, chunk borders agree on vertex positions within `SelfTestQuantumPerVoxel` (the third argument sets it: `64` ≈ 0.78 cm is the shipped regression tolerance, `1024` ≈ 0.049 cm the strict probe, `-1` the strictest probe the check can express - as many steps per voxel as the 32-bit edge keys carry over the region being measured, logged against the float32 spacing at those coordinates), winding is consistent. Each `SelfTest LOD…` line also reports `unfilled window cells` (demanded chunks that are neither resident, requested, nor covered by a finer window) and `pending-unload resident`; when either is non-zero the verdict reads `RESULT BROKEN (STREAMING NOT SETTLED)`, because the open edges are holes in the resident set rather than a mesh defect. A following `SelfTest LOD…: resident index range …, resident outside its window=N` line separates the other streaming residue from a seam fault: it prints the index box the resident chunks of that LOD actually occupy, compared with the window that LOD was asked to fill, and counts the chunks sitting outside it (see Troubleshooting §2.1 for what a non-zero count means). |
| `VoxelTerrain.BenchEdit [radiusCm] [iterations] [delaySec] [spread]` | console command | Carves and fills a sphere brush next to the view target and reports what one edit costs: partial re-mesh calls, cells swept, triangles kept, triangles appended, vertices, and the time split between the filter plus re-mesh sweep and re-deriving the normals. `delaySec` schedules the measurement that many seconds later, so it can be taken on a world that has streamed in instead of at startup, when nothing is resident. `spread 1` fires one edit pair per streaming tick instead of one synchronous burst — the rate a held mouse button edits at — and reports how many frames the deferred collision cook took, so the frame cost is read from the `StreamDiag fps` windows. See Architecture §5 for the measured numbers. |
| `VoxelTerrain.EditStats`, `VoxelTerrain.EditStats.Reset` | console command | The per-edit counters: `EditDiag: N ApplyEdit call(s), M chunk re-mesh(es), K voxel write(s) \| X us per call`, then `EditDiag split (us total)` over voxels / re-mesh / bounds / render copy+push / collision / coarse invalidate / transition mask (the collision column also contains what the deferred ticker cooked between the edits), and `EditDiag per re-meshed chunk (us)`. `Reset` clears them, which is how you separate one edit from a whole session. |
| `VoxelTerrain.CollisionRebuildsPerTick [n]` | console command | Sets and reports the component property of the same name on every `UVoxelTerrainComponent`, plus how many chunks are currently waiting for a cook (`… , N chunk(s) waiting for a cook`). Set it while holding a mouse button and watch which side of the trade the frame time is on; the per-frame cap is 2 ms of cook whatever `n` says. |
| `VoxelTerrain.NormalCheck [maxLod] [detail]` | console command | Shading quality: mean angle between a stored vertex normal and the area-weighted average of the triangles that use it, the share of coplanar edge pairs whose normals differ by ≥ 15°, and how many vertices equal their own face average — that last count is what proves the geometry pass actually ran. It also prints a `slope census` (`rejected Z<=0.5 / Z<=0.25 / Z<=0` of the stored normals), which is the population the vegetation filter of §5 would reject — measured on the input today, not applied: the vegetation pipeline is still not wired (Troubleshooting §2.2) — and a `NormalCheck memory` line (`resident meshes`, `verts`, used physical, peak virtual, available virtual) so a parameter change is visible as memory instead of only as a later allocation failure. |
| `VoxelTerrain.SeamCheck [maxLod] [detail]` | console command | The seam pass: it censuses the resident meshes twice, once by **vertex** (every position that occurs in more than one place, split into *intra-chunk* — the same chunk's regular boundary layer and its own transition slab — *same-LOD chunk boundary*, and *LOD interface slab vs finer chunk*) and once by **edge** across meshes, where the dihedral angle of the two faces is reported next to the normal step so a real geometric fold can be told apart from a shading disagreement. Per category it prints the step histogram (`<1 / 1-5 / 5-15 / >=15 deg`, mean, p50/p90/p99, max), how many pairs are bitwise identical, and an `attribution` line (`flat geometry (<5 deg fold)`, `crease (>=15 deg fold)`, `flat geometry with normals >=15 deg apart`). It also states, per normal source, how many of the resident meshes were actually meshed under it — a set that mixes settings is flagged `MIXED`, because then the numbers describe the migration rather than the mesher. Acceptance line: `SEAM NORMALS CONTINUOUS` when the cross-chunk mean is < 0.5°, p99 < 2°, the ≥ 15° share < 0.10 % and the intra-chunk max step < 0.01°, otherwise `SEAM NORMALS STEP` with the four readings quoted. A bitwise-identical pair counts as exactly 0°, so the `max` column is an identity test and not an `acos` noise floor. |
| `VoxelTerrain.AutoSeamCheck [maxLod] [detail]` | console command | Runs `SeamCheck` after the last scheduled `VoxelTerrain.AutoSelfTest` run, so the seam numbers are measured on the same settled chunk set the watertight report was measured on, and only after the watertight result is known. |
| `VoxelTerrain.AutoSelfTest <delaySec> [runs] [maxLod] [detail] [quantum]`, `VoxelTerrain.AutoNormalCheck [maxLod] [detail]` | console command | The same two checks, scheduled so a command line (`-ExecCmds=…`) can drive them after the world has finished streaming; schedule the check after the last `AutoMoveView` step plus a settle margin, otherwise it measures a transient streaming state. The settled regression pair used for every streaming or mesher change in this build is `VoxelTerrain.AutoSelfTest 95 2 2 10 64` followed by `VoxelTerrain.AutoNormalCheck 2 8`; `… 10 1024` is the strict level and `… 10 -1` the finest probe the keys allow - the shipped settled world passes at every LOD under both (Troubleshooting §2.1). `quantum 0` means "leave the current value alone". |
| `VoxelTerrain.MemoryStats` | console command | Logs what the terrain holds (resident voxel cache and mesh footprint, from `GetAllocatedBytes()`), what the system can still hand out (process physical / process commit / peak commit, system commit and physical headroom) and at which cut level the guard is currently streaming - the `Terrain memory:` line, one per guard tick. Read this before touching a streaming radius. |
| `VoxelTerrain.MemoryGuard [0\|1]` | console command | Switches the guard. `0` reproduces a fixed resident set, which is how the watertight baselines in Testing_and_QA were recorded; leaving it off on a machine that cannot hold the configured windows is how the OOM comes back. |
| `VoxelTerrain.MemoryReserve <MB>` | console command | Changes `MemoryGuardReserveMB` at runtime (clamped to 128 … 16384), e.g. to give a diagnostic pass room on a small machine without editing the component. |
| `VoxelTerrain.AutoQuit [seconds]` (default 10) | console command | Ends the session that many seconds from now, i.e. it puts a finish line on a scripted run: `-ExecCmds` fires once at startup, the checks it queues land a minute and a half later, and a game otherwise ticks forever, so without this a headless regression has to be killed from outside and its verdict is lost. Implemented as `ScheduleQuit()` -> `GEngine->Exec("Quit")`, logged as `AutoQuit: session ends in N s` and `AutoQuit: ending the session, N resident chunks`. Put it last in the `-ExecCmds` list, with enough time for the scheduled checks to finish. |
| `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delaySec] [repeat] [stepSec] [sweep] [keepInAir]` | console command | Queues moves of the view target that `StreamTick` applies, so a run started from a command line actually travels across chunk boundaries. Every streaming decision that was hard to reproduce happens mid-travel — which coarse chunk is still needed, which finer chunk replaces it, when the unload slack stops mattering — and a command-line run has no other way to move a camera. `sweep 0` teleports instead of walking: a walking camera stops at the surface, so a "descend through the ground" run with `sweep 1` silently measures a camera that never moved. `keepInAir` (default 1) ends the sequence as soon as the next step would put the view target inside solid rock, and logs it. The reason is that a chunk mesh only exists at the solid/air boundary: a camera buried in ground sees the surfaces around it facing away, so they are back-face culled, the screen reads as "no terrain", and the frame time belongs to a view no player can ever have. `keepInAir 0` digs through the ground anyway. |
| `VoxelTerrain.ProbeAt [x y z]` | console command | Reports what is at that world position (default: the pawn) - whether the LOD0 voxel cache there is solid or air, its weight, and where the terrain surface of that column is. It is how "no terrain is rendered" gets separated into "nothing is streamed around the camera" and "the camera is inside solid rock". `AutoMoveView` prints the same sentence after every move. |
| `VoxelTerrain.AutoStreamRadius <xyChunks> [zChunks] [shell] [delaySec] [maxLod]` | console command | Switches every `UVoxelTerrainComponent` to that streaming window this many seconds into the same session: the A/B form of `VoxelTerrain.StreamRadius`. Two separate `-game` runs are not a comparison, because an unfocused window is throttled and a second process is not the same machine state (Architecture §8); inside one session the only thing that differs between the two halves is the window. `maxLod` -1 or omitted keeps the current `StreamingMaxLOD`. |
| `VoxelTerrain.RemeshInPlace [0\|1]` | console command | Switches `bReplaceChunkMeshInPlace` on every `UVoxelTerrainComponent` and clears the coverage-gap counters, so both re-mesh paths are measured in one session. `1` keeps a chunk's mesh on screen while its replacement is generated, `0` (shipped) drops the chunk first. Read the `StreamDiag coverage gaps` line: with `0` the re-mesh column reports the hole each re-meshed chunk opened, with `1` it stays at `0` while the next column counts the same re-meshes — and with `1` the watertight check then reports cracks, which is why `0` ships. Architecture_and_Performance §2 has both runs. |
| `VoxelTerrain.CoarseCoverFirst [0\|1]` | console command | Switches `bCoarseCoverFirst` and clears the coverage-gap counters. `1` meshes a coarse chunk immediately, band-less against finer neighbours that do not exist yet, and re-meshes it in place when they land; `0` (shipped) holds it back until that neighbour exists. Both leave nothing drawn with a hole in it; they differ in what is drawn during a load and in how much meshing is thrown away to get there. |
| `VoxelTerrain.NestingMargin [n]` | console command | Sets `MinNestingMarginChunks` on every `UVoxelTerrainComponent` (`VoxelTerrain.NestingMargin 0` reproduces align-only windows, `2` the thickness a shell of 2 guarantees; no argument logs the current value). The next streaming tick rebuilds the windows, and each `StreamDiag LOD<n>: window … nesting-margin=N` line reports the margin actually computed, warning when it is 0. This is the knob that turned `LODShellChunks 1` and `StreamingMaxLOD 3` from broken into measured (Troubleshooting §2.1). |
| `VoxelTerrain.AlignPolicy [0|1] [delaySec]` | console command | Which rounding `AlignWindowForCoverage` applies to a streaming window: `0` (shipped) is two chunks per level below the outermost one, `1` is the older `2^(MaxLOD-LOD)`. No argument logs the current mode plus the windows both rules would build for the current view; `delaySec` switches it that many seconds into the session, which is how the two rules are measured in one process. A window or alignment change resets the "windows settled" bookkeeping the settle logging uses, so the settle times after a switch are measured from the switch. Architecture §7 has the measurements and the reason two per level is enough. |
| `VoxelTerrain.OverlapCheck`, `VoxelTerrain.DumpPatch`, `VoxelTerrain.DumpCells` (and their `Auto*` variants) | console command | LOD overlap report and per-cell / per-face transition dumps, used when a watertight failure has to be traced back to the mesher input. |

---

## 9. How a chunk mesh is measured

`VoxelTerrain.NormalCheck [maxLod] [detail]` walks the resident meshes and compares the stored
`FVoxelMeshData::Normals` with the mesh's own triangles. For every vertex it accumulates the plane
normal of each triangle that uses it (`Cross(P2 - P0, P1 - P0)`, left unnormalised so the weight is
twice the triangle area) and measures the angle between that sum and the stored normal, bucketed into
`<5 / 5-15 / 15-30 / >=30 deg`. The winding matters: the opposite order points *into* the solid,
because the density is negative inside, and an early build of the check reported ~140 degrees for that
reason alone.

A second pass looks at edges shared by two triangles whose planes agree to within 2 degrees (coplanar)
and buckets the angle between the two *endpoint normals* of such an edge. It also counts normals that
are exactly `(±1,0,0)`, `(0,±1,0)` or `(0,0,±1)`, which is the fingerprint of a normal taken from a
voxel lattice instead of from geometry.

The summary separates two different complaints, because they have different fixes:

* `normal-vs-geometry mean`, `geometry-exact normals` and `chunks with no exact normal` answer “did the
  geometry normal pass run at all?”
* `flat edges … >=15` answers “does the surface have steps?”. A few percent of those are the voxel
  staircase itself and stay in any build.

A healthy regression build (`VoxelTerrain.NormalSource 0`, `VoxelTerrain.StreamRadius 8 2 2 2`, i.e. `LOD0RadiusChunksXY=8`, `LOD0RadiusChunksZ=2`, `LODShellChunks=2`, `StreamingMaxLOD=2`, settled, view target at -1 600 m) looks like this — the numbers below are the shipped regression run (`World_next64_newalign.log`), taken by `-ExecCmds="VoxelTerrain.StreamRadius 8 2 2 2, VoxelTerrain.AutoSelfTest 95 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185"`:

```text
SelfTest  LOD0: resident chunks=439 tris=4365642 requested=0 unfilled window cells=0 pending-unload resident=0
SelfTest  LOD0: resident index range [-8..9)x[-8..9)x[-2..3), resident outside its window=0
SelfTest watertight (LOD<=2, vertex tolerance 1/64 voxel): internal edges=20200921 skipped boundary edges=24022
SelfTest watertight: RESULT WATERTIGHT
Volume overlap: none (resident chunks=4225) -> RESULT CLEAN
NormalCheck LOD0: chunks=439 verts=2246957 tris=4365642 | normal-vs-geometry mean=0.00 deg  <5=2246957  5-15=0  15-30=0  >=30=0
NormalCheck LOD0: geometry-exact normals=2246957  untouched up-vector normals=777  chunks fully exact=439  chunks with no exact normal=0  (normal source = 0: 0 face, 1 flat face, 2 density gradient)
NormalCheck LOD0: flat edges=5313587 (step <5=4363175  5-15=915254  >=15=35158) mean step=3.21 deg  real creases=1171228  lattice-aligned normals=1552
NormalCheck LOD0: slope census of stored normals: rejected Z<=0.5=488686 (21.75%)  Z<=0.25=392252  Z<=0=295086
NormalCheck summary: stored normals vs geometry mean=0.000 deg, 100.00 % of vertices equal their own face average, 0 chunks never touched; surface steps (coplanar faces, >=15 deg normal step)=615564 / 13818334 (4.45 %); lattice-aligned normals=19608 -> RESULT NORMALS ARE GEOMETRY-TRUE
NormalCheck memory: resident meshes=4225  verts=6963617  used 4.72 GiB physical, peak 7.21 GiB virtual, available 4.04 GiB virtual
AutoQuit: ending the session, 4225 resident chunks
Terrain memory: resident 4225 chunks, in flight 0 | voxel cache 1.25 GiB (300763 B voxels + 17956 B surface grid per chunk) | CPU mesh 0.97 GiB | terrain total 2.22 GiB
Terrain memory: process physical 4.73 GiB, process commit 6.20 GiB (peak commit 7.21 GiB) | system headroom commit 4.04 GiB, physical 4.36 GiB | guard on, cut level 0, streaming MaxLOD 2, radius cut 0, reserve 768 MB
```

Before the coverage-alignment change (§7 of Architecture) the same command line ran under the older
`2^(MaxLOD-LOD)` rounding and reported 646 / 347 / 529 chunks, `resident chunks=5324`, internal edges
22 199 875, `used 6.97 GiB physical, peak 11.53 GiB virtual` (`World_next64_oldalign.log` reproduces it exactly,
`VoxelTerrain.AlignPolicy 1` still produces it). Everything in the block above except the two memory lines is
bit-reproducible from one run to the next (re-confirmed on the current build by `margin_822.log`: 4 225 resident
chunks, 1 372 with geometry, 12.85 M triangles, internal edges 20 200 921, `nesting-margin=2` at LOD1 and LOD2, and
128.0-128.8 fps settled); the memory lines are OS readings and drift by a few hundredths of a GiB,
what matters there is the order of magnitude and the trend when a parameter changes, not the last digit.

The tolerance levels this build is regression-checked at, all on the shipped windows and all settled (the first
three rows were recorded under the older window alignment, `VoxelTerrain.AlignPolicy 1`; the shipped rule measures
6 544 233 / 11 556 293 / 20 200 921 at the same radii, `World_next64_newalign.log`):

| Command | Internal edges LOD0 / LOD≤1 / LOD≤2 | Log |
|---|---|---|
| `AutoSelfTest 95 2 2 10 64`, `NormalSource 0` | 9 201 020 / 13 555 247 / 22 199 875 | `World_x_m0_64.log` |
| `AutoSelfTest 95 1 2 10 64`, `NormalSource 1` | 9 637 729 / 13 927 544 / 22 446 166 | `World_x_m1_64.log` |
| `AutoSelfTest 95 1 2 10 -1` (finest the keys allow), `NormalSource 0` **and** `NormalSource 1` | 9 201 072 / 13 555 326 / 22 199 935 | `World_x_m0_bit.log`, `World_x_m1_bit.log` |

All four runs end `RESULT CLEAN` plus `RESULT WATERTIGHT` at LOD0 / LOD≤1 / LOD≤2. Read the mode-1 1/64 row
with care: its counts are larger because that session settled a different resident index window (678 / 337 /
529 chunks against 646 / 347 / 529), not because mode 1 meshes differently - where the two modes settled on
the same resident set (5324 chunks), the finest probe reports the same counts for both, which is the point of
checking that the watertight verdict does not depend on the normal source. The finest-probe row is also the
level that used to be unreachable: `1/419430` voxel (a key every 0.000238 cm) is ~400× finer than the old
1/1024 limit.

Both tolerances are also run with the camera walking, which meshes the world in a different order:
`-ExecCmds="VoxelTerrain.AutoMoveView 1200 600 0 12 34 4, VoxelTerrain.AutoSelfTest 175 1 2 10 64,
VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 215"` and
`-ExecCmds="VoxelTerrain.AutoMoveView 2400 1200 0 12 22 3, VoxelTerrain.AutoSelfTest 95 2 2 10 1024,
VoxelTerrain.AutoQuit 165"`. Both end `RESULT CLEAN` plus `RESULT WATERTIGHT` at LOD0 / LOD≤1 / LOD≤2
(`World_verify_walk64.log`, `World_verify_move_1024.log`); what a check fired while the moves are still in
flight means is in Troubleshooting §2.1.

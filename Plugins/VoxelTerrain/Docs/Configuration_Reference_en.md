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
| `LOD0RadiusChunksXY` | `int32` | `8` | 2 … 16 | Load radius around the pawn in **chunks** (square footprint, X and Y). |
| `LOD0RadiusChunksZ` | `int32` | `2` | 1 … 6 | Vertical load radius in chunks. |
| `UnloadDelay` | `float` | `2.0` | 0.5 … 10 s | Grace period a chunk must stay outside the unload radius before it is evicted. |
| `bGenerateCollision` | `bool` | `true` | — | Master switch of the collision pool. Turning it off releases all collision proxies. |
| `CollisionRadius` | `FIntVector` | `(1,1,1)` | (0,0,0) … (3,3,3) | Half-extent, in chunks, of the box around the pawn that stays collidable. |
| `bStreamingMemoryGuard` | `bool` | `true` | on, except for a fixed-set regression baseline | Every `StreamTick` reads what the OS still has to give (`FPlatformMemory::GetStats`) and, when the **commit** headroom falls under `MemoryGuardReserveMB`, streams at a smaller setting instead of asking for more chunks: outermost LOD shell first, then the next, and only after every shell is gone the window radii; what it gives up is reclaimed immediately, skipping `UnloadDelay`. Without it, a world that does not fit dies in `FMemory::Malloc` ("Ran out of memory allocating N bytes") usually on the render thread while a chunk's vertex buffer is being created. Turn it off only to reproduce a fixed resident set. |
| `MemoryGuardReserveMB` | `int32` | `768` | 128 … 16384 MB | Commit (MB) the guard insists on leaving unspent after the terrain has taken what it wants: the editor, the renderer, collision cooking, the transient spike of a chunk generation and a diagnostic pass all live inside this reserve (`VoxelTerrain.AutoSelfTest` at the shipped windows holds ~22 million edge records). The watertight check takes its own safety margin from the same number. Compare against `VoxelTerrain.MemoryStats`; change at runtime with `VoxelTerrain.MemoryReserve`. |
| `MaxResidentChunks` | `int32` | `0` | 0 = no ceiling | Hard ceiling on resident chunks, independent of what the system reports. One LOD0 chunk costs its voxel cache (`300 763 × sizeof(FVoxel)`), 18 KB of surface grid, its CPU-side mesh and a GPU copy of it. |
| `NoiseLayers` | `TArray<FVoxelNoiseLayerInfo>` | empty | 1 … 4 layers | 2D height noise (section 4). |
| `NoiseLayers3D` | `TArray<FVoxelNoiseLayer3DInfo>` | empty | 0 … 2 layers | 3D volume noise, used by the cave system (section 4). |
| `BiomeTexture` | `UTexture2D` | `nullptr` | square, R channel = biome id | Vegetation biome map (experimental, see limitations). |
| `VegetationConfigs` | `TArray<FVoxelVegetationConfig>` | empty | — | Vegetation rules (experimental). |
| `VoxelGeneratorClass` | `TSubclassOf<UVoxelGenerator>` | `UVoxelGenerator` | any subclass | Class instantiated in `BeginPlay()`; swap it to plug in your own generator. `EditAnywhere`, `BlueprintReadWrite`, `AllowPrivateAccess`. |

Streaming cost grows with the volume of the load box: the candidate scan visits
`(2·XY + 1)² · (2·Z + 1)` chunks — `8/2` → `17·17·5 = 1445`, `14/4` → `29·29·9 = 7599`.
The per-tick request budget is fixed (8 / 16 / 24 requests, see
`Architecture_and_Performance_en.md` §2), so a larger radius mainly means a longer warm-up and more
resident chunks, not a bigger frame spike.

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
| `VoxelTerrain.NormalSource` | console variable, `int32`, default `0` | Which normals a **newly meshed** chunk stores: `0` = area-weighted face normals, `1` = one normal per triangle (the vertices are split, faceted shading, about three times the vertices), `2` = the old density-gradient normals, kept only for A/B comparison. Set it in the console (`VoxelTerrain.NormalSource 2`) or on the command line (`-VoxelTerrain.NormalSource=2`). Chunk meshes that are already resident keep the normals they were built with — run `VoxelTerrain.RebuildChunks` after changing it. |
| `VoxelTerrain.RebuildChunks` | console command | Drops and re-requests every resident chunk mesh of every `UVoxelTerrainComponent` in the world, so a `NormalSource` change (or any mesher change) is visible without restarting. Streaming refills the meshes over the next few ticks. |
| `VoxelTerrain.StreamRadius <xyChunks> [zChunks] [shell] [maxLod]` | console command | Changes `LOD0RadiusChunksXY` / `LOD0RadiusChunksZ` / `LODShellChunks` on every `UVoxelTerrainComponent` at runtime; when the fourth argument is given it also sets `StreamingMaxLOD`. Handy for measuring the streaming cost and for testing odd radii, which are the case the LOD window alignment exists to handle. Streaming all the way to `VoxelLOD::MaxLOD` (`maxLod 3`) is not supported — see Troubleshooting §2.1. |
| `VoxelTerrain.SelfTest [maxLod] [detail] [quantum]` | console command | Manifold / watertight check of the resident meshes: shared edges carry the same number of triangles, chunk borders agree on vertex positions within `SelfTestQuantumPerVoxel` (the third argument sets it: `64` ≈ 0.78 cm is the shipped regression tolerance, `1024` ≈ 0.049 cm the strict probe, `-1` the strictest probe the check can express - as many steps per voxel as the 32-bit edge keys carry over the region being measured, logged against the float32 spacing at those coordinates), winding is consistent. Each `SelfTest LOD…` line also reports `unfilled window cells` (demanded chunks that are neither resident, requested, nor covered by a finer window) and `pending-unload resident`; when either is non-zero the verdict reads `RESULT BROKEN (STREAMING NOT SETTLED)`, because the open edges are holes in the resident set rather than a mesh defect. A following `SelfTest LOD…: resident index range …, resident outside its window=N` line separates the other streaming residue from a seam fault: it prints the index box the resident chunks of that LOD actually occupy, compared with the window that LOD was asked to fill, and counts the chunks sitting outside it (see Troubleshooting §2.1 for what a non-zero count means). |
| `VoxelTerrain.BenchEdit [radiusCm] [iterations] [delaySec]` | console command | Carves and fills a sphere brush next to the view target and reports what one edit costs: partial re-mesh calls, cells swept, triangles kept, triangles appended, vertices, and the time split between the filter plus re-mesh sweep and re-deriving the normals. `delaySec` schedules the measurement that many seconds later, so it can be taken on a world that has streamed in instead of at startup, when nothing is resident. See Architecture §5 for the measured numbers. |
| `VoxelTerrain.NormalCheck [maxLod] [detail]` | console command | Shading quality: mean angle between a stored vertex normal and the area-weighted average of the triangles that use it, the share of coplanar edge pairs whose normals differ by ≥ 15°, and how many vertices equal their own face average — that last count is what proves the geometry pass actually ran. It also prints a `slope census` (`rejected Z<=0.5 / Z<=0.25 / Z<=0` of the stored normals), which is the population the vegetation filter of §5 would reject — measured on the input today, not applied: the vegetation pipeline is still not wired (Troubleshooting §2.2) — and a `NormalCheck memory` line (`resident meshes`, `verts`, used physical, peak virtual, available virtual) so a parameter change is visible as memory instead of only as a later allocation failure. |
| `VoxelTerrain.AutoSelfTest <delaySec> [runs] [maxLod] [detail] [quantum]`, `VoxelTerrain.AutoNormalCheck [maxLod] [detail]` | console command | The same two checks, scheduled so a command line (`-ExecCmds=…`) can drive them after the world has finished streaming; schedule the check after the last `AutoMoveView` step plus a settle margin, otherwise it measures a transient streaming state. The settled regression pair used for every streaming or mesher change in this build is `VoxelTerrain.AutoSelfTest 95 2 2 10 64` followed by `VoxelTerrain.AutoNormalCheck 2 8`; `… 10 1024` is the strict level and `… 10 -1` the finest probe the keys allow - the shipped settled world passes at every LOD under both (Troubleshooting §2.1). `quantum 0` means "leave the current value alone". |
| `VoxelTerrain.MemoryStats` | console command | Logs what the terrain holds (resident voxel cache and mesh footprint, from `GetAllocatedBytes()`), what the system can still hand out (process physical / process commit / peak commit, system commit and physical headroom) and at which cut level the guard is currently streaming - the `Terrain memory:` line, one per guard tick. Read this before touching a streaming radius. |
| `VoxelTerrain.MemoryGuard [0\|1]` | console command | Switches the guard. `0` reproduces a fixed resident set, which is how the watertight baselines in Testing_and_QA were recorded; leaving it off on a machine that cannot hold the configured windows is how the OOM comes back. |
| `VoxelTerrain.MemoryReserve <MB>` | console command | Changes `MemoryGuardReserveMB` at runtime (clamped to 128 … 16384), e.g. to give a diagnostic pass room on a small machine without editing the component. |
| `VoxelTerrain.AutoQuit [seconds]` (default 10) | console command | Ends the session that many seconds from now, i.e. it puts a finish line on a scripted run: `-ExecCmds` fires once at startup, the checks it queues land a minute and a half later, and a game otherwise ticks forever, so without this a headless regression has to be killed from outside and its verdict is lost. Implemented as `ScheduleQuit()` -> `GEngine->Exec("Quit")`, logged as `AutoQuit: session ends in N s` and `AutoQuit: ending the session, N resident chunks`. Put it last in the `-ExecCmds` list, with enough time for the scheduled checks to finish. |
| `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delaySec] [repeat] [stepSec]` | console command | Queues moves of the view target that `StreamTick` applies with `AddActorWorldOffset`, so a run started from a command line actually travels across chunk boundaries. Every streaming decision that was hard to reproduce happens mid-travel — which coarse chunk is still needed, which finer chunk replaces it, when the unload slack stops mattering — and a command-line run has no other way to move a camera. |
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

A healthy default build (`VoxelTerrain.NormalSource 0`, `LOD0RadiusChunksXY=8`, `LOD0RadiusChunksZ=2`, `LODShellChunks=2`, `StreamingMaxLOD=2`, settled) looks like this — the numbers below are the shipped regression run, taken by `-ExecCmds="VoxelTerrain.AutoSelfTest 95 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185"`:

```text
SelfTest  LOD0: resident chunks=646 tris=6137162 requested=0 unfilled window cells=0 pending-unload resident=0
SelfTest  LOD0: resident index range [-8..11)x[-8..11)x[-4..3), resident outside its window=0
SelfTest watertight (LOD<=2, vertex tolerance 1/64 voxel): internal edges=22199875 skipped boundary edges=24022
SelfTest watertight: RESULT WATERTIGHT
Volume overlap: none (resident chunks=5324) -> RESULT CLEAN
NormalCheck LOD0: chunks=646 verts=3159748 tris=6137162 | normal-vs-geometry mean=0.00 deg  <5=3159748  5-15=0  15-30=0  >=30=0
NormalCheck LOD0: geometry-exact normals=3159748  untouched up-vector normals=980  chunks fully exact=646  chunks with no exact normal=0  (normal source = 0: 0 face, 1 flat face, 2 density gradient)
NormalCheck LOD0: flat edges=7535826 (step <5=6252408  5-15=1226493  >=15=56925) mean step=3.12 deg  real creases=1579458  lattice-aligned normals=2174
NormalCheck LOD0: slope census of stored normals: rejected Z<=0.5=867601 (27.46%)  Z<=0.25=691428  Z<=0=538447
NormalCheck summary: stored normals vs geometry mean=0.000 deg, 100.00 % of vertices equal their own face average, 0 chunks never touched; surface steps (coplanar faces, >=15 deg normal step)=625075 / 15562342 (4.02 %); lattice-aligned normals=20102 -> RESULT NORMALS ARE GEOMETRY-TRUE
NormalCheck memory: resident meshes=5324  verts=7651024  used 6.97 GiB physical, peak 11.53 GiB virtual, available 3.44 GiB virtual
AutoQuit: ending the session, 5324 resident chunks
```

Everything in that block except the `NormalCheck memory` line is bit-reproducible: a re-run of the same
command line on the same build (2026-12-06, `Saved/Logs/World_verify_64.log`) reported the same resident
counts, the same triangle counts, the same internal / skipped boundary edge counts, the same flat-edge and
slope-census buckets and the same `AutoQuit: … 5324 resident chunks`. The memory line is an OS reading and
drifts by a few hundredths of a GiB between runs (6.97 / 11.53 in one run, 7.00 / 11.51 in the re-run);
what matters there is the order of magnitude and the trend when a parameter changes, not the last digit.

The tolerance levels this build is regression-checked at, all on the shipped windows and all settled:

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

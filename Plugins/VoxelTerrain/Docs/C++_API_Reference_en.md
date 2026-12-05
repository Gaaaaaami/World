# C++ API Reference

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

Module name: **`VoxelTerrain`** · export macro: **`VOXELTERRAIN_API`** · add to your game module:

```csharp
PublicDependencyModuleNames.AddRange(new string[] { "VoxelTerrain" });
```

Headers (all in `Source/VoxelTerrain/Public/`):

| Header | Contents |
|---|---|
| `VoxelTerrain.h` | module class `VoxelTerrainModule`, log category `LogVoxelTerrain` |
| `VoxelTerrainComponent.h` | `FVoxelNoiseLayerInfo`, `FVoxelNoiseLayer3DInfo`, `FVoxelVegetationConfig`, `UVoxelTerrainComponent` |
| `VoxelInteractionActor.h` | `AVoxelInteractionActor` |
| `VoxelGenerator.h` | `FVoxelGeneratorSettings`, `UVoxelGenerator`, `VOXEL_USE_NOISE_TEXTURE` |
| `VoxelSceneProxy.h` | `FVoxelSceneProxy` |
| `VoxelMeshData.h` | `FVoxelMeshData` |
| `VoxelChunkData.h` | `FVoxelChunkData` |
| `VoxelTypes.h` | `VoxelConfig`, `FChunkKey`, `FVoxel`, `FVoxelWeight`, `FVoxelEditTask`, `FVegetationInstanceData`, `FVoxelModificationMap` |
| `TransvoxelMesher.h` | `FTransvoxelMesher` |
| `ThirdParty/Transvoxel/Transvoxel.h` | MIT look-up data (not part of the plugin API) |

```cpp
#include "VoxelTerrainComponent.h"     // component + config structs
#include "VoxelInteractionActor.h"     // mouse editing actor
#include "VoxelGenerator.h"            // custom generators
#include "VoxelTypes.h"                // chunk key, voxel, constants
```

---

## 1. Threading contract (read this section first)

| Work | Thread |
|---|---|
| `ApplyEdit`, `StreamTick`, `OnChunkGenerated`, collision-pool calls, all `TMap`/`TSet` members | **game thread** |
| `UVoxelGenerator::GenerateChunk`, `FTransvoxelMesher::*`, `CalculateVegetationForChunk` | **thread pool** (`Async(EAsyncExecution::ThreadPool, …)`) |
| `FVoxelSceneProxy::*_RenderThread`, vertex factory initialisation, `GetDynamicMeshElements` | **render thread** |

Rules enforced by the implementation:

* Async tasks capture only **weak pointers** (`TWeakObjectPtr<UVoxelTerrainComponent>`,
  `TWeakObjectPtr<UVoxelGenerator>`) and payloads **by value / as
  `TSharedPtr<…, ESPMode::ThreadSafe>`**. If the component is destroyed first, in-flight tasks become
  no-ops.
* Results are brought back to the game thread with
  `AsyncTask(ENamedThreads::GameThread, …)` before anything touches `ChunkMeshes`,
  `ChunkVoxelData`, `ChunkVersions` or the scene proxy.
* Every chunk carries a version number (`ChunkVersions`); a result whose version no longer matches at
  completion time is dropped, so edits made while a chunk is being generated always win.
* **Never** iterate `ChunkMeshes` or the other containers from a background thread.

---

## 2. `UVoxelTerrainComponent`

```cpp
UCLASS(ClassGroup = Voxel, Blueprintable, meta = (BlueprintSpawnableComponent))
class VOXELTERRAIN_API UVoxelTerrainComponent : public UPrimitiveComponent
```

### Public functions

| Signature | Thread | Notes |
|---|---|---|
| `UVoxelTerrainComponent()` | any (constructor) | sets `PrimaryComponentTick.bCanEverTick = false`, `CastShadow = true`, `bUseAsOccluder = false`, `VoxelGeneratorClass = UVoxelGenerator::StaticClass()`. |
| `void ApplyEdit(const FVector& WorldPos, float Radius, bool bIsAdd)` | game | Sphere brush. `BlueprintCallable`. Writes the SDF-derived weights into the voxel cache of every overlapped chunk **and a 1-voxel-thick halo into the 26 neighbour chunks**, increments their version numbers, re-meshes synchronously (`FTransvoxelMesher::GenerateRegularPartial`), pushes to the scene proxy and refreshes their collision sections. Unloaded chunks are skipped. |
| `void StreamTick()` | game | `UFUNCTION(BlueprintNativeEvent)`. Streaming heartbeat, called every **0.16 s** by a repeating `FTSTicker` (`TickHandle`). Overridable from Blueprint (*Call Parent Function*). |
| `FIntVector WorldToBaseChunk(const FVector& WorldPos) const` | any | `FMath::FloorToInt(WorldPos.Axis / (ChunkSize · VoxelSize))` per axis (i.e. `/ 6400`); correct for negative coordinates. |
| `void OnChunkGenerated(FChunkKey Key, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh, TSharedPtr<FVoxelChunkData> VoxelData, int32 Version)` | game | Completion callback. Drops outdated versions, stores mesh/voxel data, expands `LocalBounds`, forwards to the scene proxy. |
| `void SpawnChunkAsyncTask(const FChunkKey& Key, int32 CurrentVersion)` | game | Dispatches "generate → mesh → world offset/UVs/bounds" to the thread pool. |
| `void PrewarmCollisionPool(int32 PoolSize)` | game | Pre-creates N hidden `UProceduralMeshComponent`s (256 by default in `BeginPlay`). |
| `UProceduralMeshComponent* AcquireCollisionComponent()` | game | Takes one from the pool, enables `COLLISION_QUERY \| COLLISION_PHYSICS`. Returns `nullptr` when the pool is empty. |
| `void ReturnCollisionComponent(UProceduralMeshComponent* PMC)` | game | `ClearAllMeshSections()`, disables collision, returns it to the pool. |
| `void LoadNoiseTextureData()` | game | Reads `NoiseLayers` / `NoiseLayers3D` into float arrays and publishes them as `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D`. |
| `virtual FPrimitiveSceneProxy* CreateSceneProxy() override` | render | Always returns `new FVoxelSceneProxy(this, TerrainMaterial)` — the shipped code has no preview-world or `bDisableRender` special case. |
| `virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override` | render/game | Returns `LocalBounds`; returns `FBoxSphereBounds(FBox(FVector(-100000), FVector(100000)))` while no chunk is loaded yet, so early culling does not hide the terrain. |
| `virtual void GetUsedMaterials(TArray<UMaterialInterface*>&, bool bGetDebugMaterials = false) const override` | game/render | Reports `TerrainMaterial`; reports the engine default surface material when none is set — required so the Cooker keeps the material in the package. |
| `virtual void BeginPlay() override` | game | Creates the generator, loads noise/biome textures, pre-warms both pools (collision 256, HISM 256), installs the two tickers. |
| `virtual void EndPlay(const EEndPlayReason::Type) override` | game | `FTSTicker::GetCoreTicker().RemoveTicker(...)` for both handles, then `ClearAllCollisions()`. |

### Debug and measurement entry points

Nothing in this block changes gameplay behaviour: it is the surface the console commands of
`Configuration_Reference_en.md` §8 call, and the reason the measured numbers in
`Architecture_and_Performance_en.md` §2 / §4 / §5 are reproducible instead of anecdotal.

| Signature | Thread | Notes |
|---|---|---|
| `int32 SelfTestWatertight() const` | game | `UFUNCTION(BlueprintCallable, Category = "Voxel\|Debug")`. Manifold / watertight pass over every resident chunk mesh — the same test `Tools/tv_lod3.py` runs offline. Returns the number of problem edges (0 = watertight). Console: `VoxelTerrain.SelfTest`. |
| `int32 RunWatertightCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const` | game | Same check restricted to chunks with `LOD <= MaxLODToCheck`. Edge keys are 32-bit and region-relative, the table is reserved from an `EstimatedEdges` estimate, and a pass that cannot fit is reported as a clear verdict instead of dying inside an allocation. A `BROKEN` verdict is labelled `(STREAMING NOT SETTLED)` when the unsettled count accounts for it. |
| `int64 CountUnsettledChunks(int32 MaxLODToCheck, int64 OutMissing[VoxelLOD::MaxLOD + 1] = nullptr, int64 OutPendingUnload[VoxelLOD::MaxLOD + 1] = nullptr) const` | game | How far the resident set is from a settled one, in chunks: `Missing` window cells (not resident, not requested, not covered by a finer window) and `PendingUnload` residents (outside their own window plus the one chunk of slack the unload rule allows, or covered by a finer window). Both are kept for `UnloadDelay` seconds. |
| `int32 RunVolumeOverlapCheck() const` | game | Structural duplicate test: resident chunks sharing volume with finer resident chunks. `none` is the healthy verdict; offenders print with their LOD, whether they are inside their own window, and whether they survive only on unload slack. |
| `void RunNormalCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const` | game | Shading-quality pass: stored vertex normal vs the area-weighted normal of the geometry that actually uses it (wound `Cross(P2 - P0, P1 - P0)`, the operand order that points *out* of the solid), dihedral-vs-normal-step over every mesh edge, count of lattice-aligned normals, plus the `slope census` (`Z<=0.5 / Z<=0.25 / Z<=0` of the stored normals) and a `NormalCheck memory` line. The census is a measurement of what the vegetation filter *would* reject — the vegetation pipeline is still not wired. |
| `int32 RebuildResidentChunks()` | game | Drops and re-requests every resident chunk mesh — the debug entry for a change that only affects chunks meshed after it (`VoxelTerrain.NormalSource` being the one). |
| `void ScheduleSelfTest(float DelaySeconds, int32 Runs, int32 MaxLodToCheck, int32 DetailReports = 0)` | game | `UFUNCTION(BlueprintCallable)`. Runs the self-test from `StreamTick` after a delay, so it lands on a world that has actually streamed in. `bAutoSelfTest` / `AutoSelfTestDelay` / `AutoSelfTestRuns` are the property-driven equivalent. |
| `void QueueNormalCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports)` | game | Queues one shading pass to run after the last scheduled self-test. |
| `void QueueDumpAfterSelfTest(const FDumpRequest& Request)` | game | Queues one cell / patch dump to run together with the scheduled self-test, i.e. against the same resident set the check just judged. |
| `void AddPendingViewMove(double DueTime, const FVector& Offset)` | game | Queues a move of the view target (the pawn or spectator the streaming anchor follows) for `StreamTick` to apply at `DueTime`. Every interesting streaming decision happens as the anchor crosses a chunk boundary, and a run started from a command line has no way to move a camera — this is how the travelling case gets measured. Console: `VoxelTerrain.AutoMoveView`. |
| `void RunBenchEdit(float RadiusWorldUnits, int32 Iterations)` | game | Carves and fills a sphere brush next to the view target and reports where the time went, read back from `FTransvoxelMesher::GetPartialTimings()`. |
| `void ScheduleBenchEdit(double DueTime, float RadiusWorldUnits, int32 Iterations)` | game | Defers `RunBenchEdit` to `DueTime` so the measurement is taken on a world that has streamed in instead of at startup, when nothing is resident. |
| `void DumpTransitionPatch(const FChunkKey& Key, int32 Face, int32 Cu0, int32 Cu1, int32 Cv0, int32 Cv1) const` | game | Prints what the transition layer of one chunk face sees for a window of its 64×64 transition cells: the nine full-resolution plane weights, the 9-bit case, the table class, the table's edge list, and the interpolated world position of every crossing. A crack reported by `RunWatertightCheck` can be replayed from this output in `Tools/tv_lod3.py`. |
| `void DumpChunkCells(const FChunkKey& Key, int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1) const` | game | Same for a window of a chunk's regular cells. |

### Public data members (game thread only)

| Member | Type | Notes |
|---|---|---|
| `ChunkMeshes` | `TMap<FChunkKey, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>>` | CPU-side copies of the generated meshes, kept for editing. |
| `ChunkVoxelData` | `TMap<FChunkKey, TSharedPtr<FVoxelChunkData>>` | Density cache that `ApplyEdit` reads and rewrites. |
| `ChunkLastActiveTime` | `TMap<FChunkKey, double>` | `FPlatformTime::Seconds`, drives `UnloadDelay`. |
| `ChunkVersions` | `TMap<FChunkKey, int32>` | Stale-result guard. |
| `RequestedChunks` | `TSet<FChunkKey>` | Prevents duplicate async requests. |
| `LocalBounds` | `FBox` | Union of the bounds of all resident chunks. |
| `TickHandle`, `CollisionTickHandle` | `FTSTicker::FDelegateHandle` | The 0.16 s streaming and 0.33 s collision tickers. |
| `CachedWindows` | `TArray<VoxelLOD::FLODWindow>` | The windows the streaming pass last built; the diagnostics ask their questions against the same windows. |
| `ChunkTransitionMasks` | `TMap<FChunkKey, uint8>` | The transition mask each resident chunk was meshed with; a change forces a re-mesh. |
| `PendingViewMoves` | `TArray<FPendingViewMove>` | Moves queued by `VoxelTerrain.AutoMoveView`, applied by `StreamTick` once `DueTime` has passed. |

### Editor-only vs packaged behaviour

`WITH_EDITORONLY_DATA` switches how the noise and biome textures are read:

* Editor: `UTexture2D::Source.GetMipImage(FImage&, 0)`.
* Packaged: `UTexture2D::GetPlatformData()->Mips[0].BulkData` (locked read-only,
  `ForceBulkDataResident()`), only `PF_G8` / `PF_B8G8R8A8` / `PF_R8G8B8A8` are supported.

The import settings that guarantee packaged reads are in `Configuration_Reference_en.md` §4.

---

## 3. `FVoxelSceneProxy`

```cpp
class VOXELTERRAIN_API FVoxelSceneProxy : public FPrimitiveSceneProxy
```

Each chunk is one `FChunkRender` (`FPositionVertexBuffer`, `FStaticMeshVertexBuffer`,
`FColorVertexBuffer`, `FRawStaticIndexBuffer`, `FLocalVertexFactory "FVoxelChunkVF"`, `FBox Bounds`,
`bool bReady`).

| Function | Notes |
|---|---|
| `FVoxelSceneProxy(const UVoxelTerrainComponent*, UMaterialInterface*)` | Sets `bWillEverBeLit`, `bCastDynamicShadow`, `bCastShadowAsTwoSided`, `bCastStaticShadow = false`; falls back to `UMaterial::GetDefaultMaterial(MD_Surface)` when the material is null; builds the material render proxies. |
| `void CreateRenderThreadResources(FRHICommandListBase& RHICmdList) override` | Deliberately empty in UE 5.8: chunk resources are created incrementally in `AddChunk_RenderThread`. UE 5.8 requires this function to take a `FRHICommandListBase&`. |
| `void DestroyRenderThreadResources() override` | Releases every chunk's buffers (`ReleaseChunkResources_RenderThread`). |
| `void GetDynamicMeshElements(const TArray<const FSceneView*>&, const FSceneViewFamily&, uint32 VisibilityMap, FMeshElementCollector&) const override` | One `FMeshBatch` per ready chunk per visible view (one element, `PT_TriangleList`, `SDPG_World`); uses `View->GetDynamicMeshElementsShadowCullFrustum()` for bounds culling when present, otherwise `View->ViewFrustum`; `Element.PrimitiveUniformBuffer = GetUniformBuffer()`. |
| `FPrimitiveViewRelevance GetViewRelevance(const FSceneView*) const override` | `bDrawRelevance`, `bShadowRelevance`, `bDynamicRelevance`, `bRenderInMainPass`, `bOpaque` true; `bStaticRelevance`, `bUsesLightingChannels`, `bEditorPrimitiveRelevance` false. |
| `SIZE_T GetTypeHash() const override` | Required pure virtual of `FPrimitiveSceneProxy` in UE 5.8. |
| `uint32 GetMemoryFootprint() const override` | `sizeof(*this)` plus the buffers of every resident chunk, summed per chunk: 12 B per position vertex + 32 B per static-VB vertex + 4 B per index (the colour vertex buffer is not counted). |
| `void AddChunk_RenderThread(FRHICommandListBase&, const FChunkKey&, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>)` | **Render thread only.** Called through `ENQUEUE_RENDER_COMMAND(AddVoxelChunk)`. |
| `void RemoveChunk_RenderThread(FRHICommandListBase&, const FChunkKey&)` | **Render thread only.** |

---

## 4. `UVoxelGenerator`

```cpp
UCLASS(Blueprintable, BlueprintType)
class VOXELTERRAIN_API UVoxelGenerator : public UObject
```

| Member | Signature | Notes |
|---|---|---|
| `Settings` | `FVoxelGeneratorSettings` (`UPROPERTY(EditAnywhere, BlueprintReadWrite)`) | Terrain shape parameters, see `Configuration_Reference_en.md` §3. |
| `GenerateChunk` | `void GenerateChunk(int32 ChunkX, int32 ChunkY, int32 ChunkZ, int32 LOD, FVoxelChunkData& OutChunk) const` | Called from the **thread pool**. Fills the padded 67³ density grid and the 67² `SurfaceGrid`. |
| `SampleDensityWithSurface` | `virtual float SampleDensityWithSurface(const FVector& WorldPos, float SurfaceZ) const` | Density at a world point; override it in C++ to design your own terrain (dunes, caves, strata…). Returns `> 0` on the solid side. Not `BlueprintNativeEvent` (it is called per voxel). |
| `Fbm` / `Fbm2D` | `float Fbm(const FVector&) const`, `float Fbm2D(const FVector2D&) const` | Fractal Perlin (`FMath::PerlinNoise3D/2D`), normalised by the amplitude sum. |
| `TexFbm2D` / `TexFbm3D` | `float TexFbm2D(const FVector2D&) const`, `float TexFbm3D(const FVector&) const` | Texture-layer sampling; fall back to `Fbm2D`/`Fbm` when no layers are loaded. |
| `GlobalNoiseLayers`, `GlobalNoiseLayers3D` | `static TSharedPtr<TArray<FNoiseLayerData>>`, `static TSharedPtr<TArray<FNoiseLayer3DData>>` | Published once per component by `LoadNoiseTextureData()`; shared by all chunks. |
| `FNoiseLayerData`, `FNoiseLayer3DData` | internal flattened float arrays + `Size` | Filled by the component. |

### Custom generator example

```cpp
// MyDuneGenerator.h
#pragma once
#include "VoxelGenerator.h"
#include "MyDuneGenerator.generated.h"

UCLASS()
class UMyDuneGenerator : public UVoxelGenerator
{
    GENERATED_BODY()
public:
    UMyDuneGenerator() { Settings.HillHeight = 900.f; Settings.NoiseFreq = 0.0006f; }

    virtual float SampleDensityWithSurface(const FVector& WorldPos, float SurfaceZ) const override
    {
        // Dunes: ridged noise instead of the built-in cave erosion.
        const float N = FMath::Abs(Fbm2D(FVector2D(WorldPos.X, WorldPos.Y) * Settings.NoiseFreq * 3.f));
        return (SurfaceZ + N * Settings.HillHeight) - WorldPos.Z;
    }
};
```

Set `VoxelGeneratorClass = MyDuneGenerator` on the component. `Settings` is a public
`UPROPERTY(EditAnywhere)`, so a subclass can expose it through its own properties or defaults.

---

## 5. Mesh / voxel data types

### `FVoxelMeshData`

```cpp
struct FVoxelMeshData
{
    TArray<FVector3f> Positions;   // already in world space
    TArray<FVector3f> Normals;   // source selectable: VoxelTerrain.NormalSource (see FTransvoxelMesher)
    TArray<FVector2f> UVs;         // planar UV, world XY / 400
    TArray<FColor>    Colors;      // vertex colours written by the mesher (biome / depth blend)
    TArray<uint32>    Indices;     // triangles, 3 indices each
    FBox              Bounds;      // computed on the worker thread
    void Reset();
    int32 NumTriangles() const;    // Indices.Num() / 3
};
```

Field meaning: `Positions` are already world-space coordinates; `UVs` are planar UVs (world XY / 400);
`Colors` are the vertex colours written by the mesher (biome / depth blend); `Bounds` is computed on
the worker thread.

### `FVoxelChunkData`

```cpp
struct FVoxelChunkData
{
    TArray<FVoxel> Voxels;         // PaddedStride^3 = 67^3
    TArray<float>  SurfaceGrid;    // PaddedStride^2 surface Z per column

    int32   Index(int32 x, int32 y, int32 z) const;  // chunk-local coords, range -1..65
    FVoxel& At(int32 x, int32 y, int32 z);
    const FVoxel& At(int32 x, int32 y, int32 z) const;
    float&  SurfaceAt(int32 ix, int32 iy);            // 0..66
};
```

### `VoxelTypes.h`

```cpp
namespace VoxelConfig { ChunkSize 64; ChunkStride 65; PaddedStride 67; PaddedOffset 1; VoxelSize 100.f; }

struct FChunkKey { int32 X, Y, Z, LOD;            // LOD0 integer position + LOD
                   FChunkKey(int32 X, int32 Y, int32 Z, int32 LOD = 0);
                   bool operator==(const FChunkKey&) const; };
FORCEINLINE uint32 GetTypeHash(const FChunkKey&);  // HashCombine chain, so TMap/TSet<FChunkKey> work

using FVoxelWeight = int8;
struct FVoxel { FVoxelWeight Weight = 0; uint8 Material = 0;
                bool IsSolid() const; };          // Weight < 0 -> solid

struct FVoxelEditTask { FVector WorldPos; float Radius; bool bIsAdd; };   // + GetTypeHash

struct FVegetationInstanceData { FVector Location; FRotator Rotation; FVector Scale; int32 PlantId; };

using FVoxelModificationMap = TMap<FIntVector, FVoxelWeight>;  // chunk-local coord -> new weight
                                 // helper type kept for extension; the shipped edit path works on
                                 // voxel ranges and cell ranges instead of a recorded map
```

### `FTransvoxelMesher`

```cpp
class VOXELTERRAIN_API FTransvoxelMesher
{
public:
    // Normal source used by every following meshing call; the value is the console variable
    // VoxelTerrain.NormalSource (0 face / 1 flat face / 2 density gradient).
    static EVoxelNormalSource GetNormalSource();
    static void SetNormalSource(EVoxelNormalSource InSource);

    // Full chunk (sweep over every regular cell of the padded grid) - used by streaming.
    // TransitionMask: one bit per face that has a finer resident neighbour; FineFaces: the
    // high-resolution samples of those faces (nullptr at LOD0).
    static void GenerateRegular(const FVoxelChunkData& Chunk, float VoxelSize, int32 LOD,
                               uint8 TransitionMask, const VoxelLOD::FTransitionFaceData* FineFaces,
                               const FVector3f& ChunkWorldOrigin, FVoxelMeshData& Out);

    // Transition slab covering face Face of a LOD > 0 chunk (Transvoxel 4.2 - 4.5). Appends to the
    // vertex pool GenerateRegular already filled, so the slab shares the chunk's vertices.
    static void GenerateTransitionFace(const FVoxelChunkData& Chunk,
                                      const VoxelLOD::FTransitionFaceData& FineFaces, int32 Face,
                                      uint8 TransitionMask, float VoxelSize, int32 LOD,
                                      const FVector3f& ChunkWorldOrigin, FVoxelMeshData& Out);

    // Only the cells inside [CellMin, CellMax] (chunk-local cell coordinates) - used after an edit.
    // Triangles outside the range are kept and the indices are remapped onto the kept vertices.
    static void GenerateRegularPartial(const FVoxelChunkData& Chunk, float VoxelSize,
                                      const FVector3f& ChunkWorldOrigin,
                                      const FIntVector& CellMin, const FIntVector& CellMax,
                                      FVoxelMeshData& InOut);

    // Normal passes over a range: FirstIndex / FirstVertex let a caller cover the whole mesh, only
    // an appended transition slab, or only the triangles a partial rebuild appended.
    static void ApplyFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex);
    static void ApplyFlatFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex);

    // Cost counters for the editing path, summed over every GenerateRegularPartial call since the
    // last reset. Edits run on the game thread, so these are plain fields, not atomics.
    struct FPartialTimings
    {
        int32   Calls = 0;
        double  SweepMs = 0.0;      // filter kept triangles + re-mesh of the edited cell box
        double  ShadingMs = 0.0;    // the ApplyFaceNormals / ApplyFlatFaceNormals pass
        int64   CellsSwept = 0;
        int64   KeptTris = 0;
        int64   NewTris = 0;
        int64   Verts = 0;
    };

    static FPartialTimings GetPartialTimings();
    static void ResetPartialTimings();
};
```

`GenerateRegular` / `GenerateRegularPartial` use the regular Transvoxel cell tables and
`GenerateTransitionFace` uses the transition tables for the faces of a `LOD > 0` chunk that has a
finer resident neighbour, which is what makes multi-LOD chunk borders stitch (see
`Troubleshooting_and_Limitations_en.md` §2.1 and `VoxelTerrain.SelfTest`).

`GetPartialTimings()` is how the cost of an edit is attributed instead of guessed. The split that
matters is `SweepMs` against `ShadingMs`: the sweep is proportional to the edited cell box, while the
shading pass is proportional to the whole chunk mesh, because a partial rebuild has already deleted
triangles and the normals its kept vertices carry are therefore stale. A normal source that recomputes
every vertex of a chunk makes one edit cost like a full re-mesh of that chunk — measured at the shipped
radii, 16 edits of a 300 cm brush cost 62.2 ms with `NormalSource 0` (4.2 ms of it in shading) and
185.4 ms with `NormalSource 1` (3.3 ms in shading but three times the vertices to copy). Full table and
the reason `1` is cheaper to shade and still three times more expensive per edit:
`Architecture_and_Performance_en.md` §5. `VoxelTerrain.BenchEdit` reads these counters.

---

## 6. `AVoxelInteractionActor`

```cpp
UCLASS(ClassGroup = Voxel, Blueprintable)
class VOXELTERRAIN_API AVoxelInteractionActor : public AActor
```

| Member | Signature | Notes |
|---|---|---|
| — | | The actor **holds no** component reference: `HandleMouseClick()` traces from the player view point and edits the `UVoxelTerrainComponent` of the **hit actor** (`Hit.GetActor()->FindComponentByClass<UVoxelTerrainComponent>()`). Trace channel `ECC_Visibility`, the controlled pawn is ignored, and the edit point is pushed a further `max(EditRadius·0.5, 50)` cm along the view direction. |
| `MaxTraceDistance` / `EditRadius` / `EditCooldown` | `float` (`EditAnywhere`, `BlueprintReadWrite`) | `1000` / `150` / `0.1` |
| mouse polling | local `FKey` values inside `Tick()` | `"LeftMouseButton"` carves, `"RightMouseButton"` fills, polled with `APlayerController::IsInputKeyDown` (no input mapping needed) |
| `CachedPC` | `TObjectPtr<APlayerController>` (private) | filled in `BeginPlay()` with `UGameplayStatics::GetPlayerController(this, 0)` |
| `virtual void Tick(float DeltaTime) override` | | `PrimaryActorTick.bCanEverTick = true` |

To drive edits from something else (weapon hits, spells, a mining rig), call the component directly:

```cpp
TerrainComponent->ApplyEdit(HitLocation, 250.f, /*bIsAdd=*/false);
```

---

## 7. Engine APIs used by this plugin (verified against the UE 5.8 source tree)

| API | Engine header (UE 5.8) | Use |
|---|---|---|
| `UPrimitiveComponent::CreateSceneProxy` | `Runtime/Engine/Classes/Components/PrimitiveComponent.h` | custom rendering path |
| `FPrimitiveSceneProxy` (`GetTypeHash`, `CreateRenderThreadResources(FRHICommandListBase&)`, `DestroyRenderThreadResources`, `GetDynamicMeshElements`, `GetViewRelevance`, `GetMemoryFootprint`) | `Runtime/Engine/Public/PrimitiveSceneProxy.h` | chunk storage on the render thread |
| `FLocalVertexFactory` (`FDataType`, `BindPositionVertexBuffer`, `BindTangentVertexBuffer`, `BindPackedTexCoordVertexBuffer`, `BindColorVertexBuffer`, `SetData`, `InitResource`, `ReleaseResource`), `FPositionVertexBuffer::Init(NumVerts)`, `FStaticMeshVertexBuffer::Init(NumVerts, 1)` (`SetVertexTangents`, `SetVertexUV`), `FColorVertexBuffer::Init(NumVerts)`, `FRawStaticIndexBuffer::SetIndices(TArray<uint32>, EIndexBufferStride::Force32Bit)` | `Runtime/Engine/Public/LocalVertexFactory.h`, `Runtime/Engine/Public/Rendering/*.h`, `Runtime/Engine/Public/RawIndexBuffer.h` | chunk geometry upload |
| `UMaterial::GetDefaultMaterial(MD_Surface)` | `Runtime/Engine/Public/Materials/Material.h` | material fallback |
| `UTexture::GetMipImage`, `FTexturePlatformData`, `FTexture2DMipMap::BulkData` | `Runtime/Engine/Classes/Engine/Texture.h`, `VolumeTexture.h` | CPU noise reading |
| `UProceduralMeshComponent::CreateMeshSection_LinearColor(int32, const TArray<FVector>&, const TArray<int32>&, const TArray<FVector>& Normals, const TArray<FVector2D>& UV0, const TArray<FLinearColor>&, const TArray<FProcMeshTangent>&, bool bCreateCollision, bool bSRGBConversion)`, `ClearAllMeshSections` | `Engine/Plugins/Runtime/ProceduralMeshComponent/Source/ProceduralMeshComponent/Public/ProceduralMeshComponent.h` | collision |
| `UInstancedStaticMeshComponent::AddInstance(const FTransform&, bool bWorldSpace)`, `ClearInstances`, `UHierarchicalInstancedStaticMeshComponent` | `Runtime/Engine/Classes/Components/InstancedStaticMeshComponent.h`, `HierarchicalInstancedStaticMeshComponent.h` | vegetation |
| `FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate, float)`, `RemoveTicker(FDelegateHandle)` | `Runtime/Core/Public/Containers/Ticker.h` | streaming / collision tick |
| `Async(EAsyncExecution::ThreadPool, lambda)`, `AsyncTask(ENamedThreads::GameThread, lambda)` | `Runtime/Core/Public/Async/Async.h` | chunk generation |
| `FMath::PerlinNoise1D/2D/3D`, `FMath::Clamp/Lerp/SmoothStep/IsNearlyEqual`, `HashCombine`, `FPlatformTime::Seconds` | `Runtime/Core/Public/Math/*.h`, `Runtime/Core/Public/HAL/PlatformTime.h` | noise, deterministic scatter, unload timing |
| `APlayerController::IsInputKeyDown(FKey)`, `FKey`, `FCollisionQueryParams`, `FHitResult` | `Runtime/Engine/Classes/GameFramework/PlayerController.h`, `Runtime/InputCore/…`, `Runtime/Engine/Public/CollisionQueryParams.h` | editing |

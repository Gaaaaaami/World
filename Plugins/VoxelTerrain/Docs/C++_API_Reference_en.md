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
| `VoxelVertexKey.h` | `FVertexPosKey`, `FEdgePosKey` — the position-bit identity the mesher welds on and the checks measure on |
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
| `void OnChunkGenerated(FChunkKey Key, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh, TSharedPtr<FVoxelChunkData> VoxelData, int32 Version)` | game | `OnChunkGenerated` also carries the in-place re-mesh branch: when the key was in `RemeshingChunks` it compares the freshly generated voxel lattice with the one it replaces (sample-for-sample, `StreamDiag coverage gaps` reports how many of them differ) and re-cooks collision from the new mesh. See `Architecture_and_Performance` §2 for why this path is shipped off. |
| `void SpawnChunkAsyncTask(const FChunkKey& Key, int32 CurrentVersion)` | game | Dispatches "generate → mesh → world offset/UVs/bounds" to the thread pool. |
| `void PrewarmCollisionPool(int32 PoolSize)` | game | Pre-creates N hidden `UProceduralMeshComponent`s (256 by default in `BeginPlay`). |
| `UProceduralMeshComponent* AcquireCollisionComponent()` | game | Takes one from the pool, enables `COLLISION_QUERY \| COLLISION_PHYSICS`. Returns `nullptr` when the pool is empty. |
| `void ReturnCollisionComponent(UProceduralMeshComponent* PMC)` | game | `ClearAllMeshSections()`, disables collision, returns it to the pool. |
| `void LoadNoiseTextureData()` | game | Reads `NoiseLayers` / `NoiseLayers3D` into float arrays and publishes them as `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D` — both halves together, through `VoxelNoiseTables::Publish()`; assigning those statics directly races the worker threads that are sampling them (Troubleshooting §1). |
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
| `int32 RunWatertightCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const` | game | Same check restricted to chunks with `LOD <= MaxLODToCheck`. Edge keys are 32-bit and region-relative; the edge count is estimated (`1.5 × triangles`) plus a 25 % reserve, the reserve is what is compared against the budget (`commit headroom − max(256 MiB, MemoryGuardReserveMB)`), and a pass that cannot fit narrows to a lower LOD and states which levels its verdict does not cover. After the fill the table reports its own measured cost (reserved / used entries, array bytes, process commit and physical working-set deltas, bytes per entry against the 48 B/entry model). A `BROKEN` verdict is labelled `(STREAMING NOT SETTLED)` when the unsettled count accounts for it, and problem edges are attributed per chunk with a histogram plus the ten worst chunks, each carrying the transition mask its mesh was built with. Before the verdict it also runs a `SelfTest mask agreement` census: every resident `LOD > 0` chunk's stored transition mask is compared with `TransitionMaskFor(Key)`, and a disagreement is reported with the chunk key, both masks and whether a task is in flight for it — the census that shows a broken seam is **not** a forgotten re-mesh. Vertex identity is decided by `SelfTestQuantumPerVoxel` (quantisation steps per LOD0 voxel: `64` ≈ 0.78 cm is the shipped tolerance, `1024` ≈ 0.049 cm the strict probe, `-1` the finest this check can express — derived from the region so the 32-bit keys still fit, and logged against the float32 spacing at those coordinates). |
| `int64 CountUnsettledChunks(int32 MaxLODToCheck, int64 OutMissing[VoxelLOD::MaxLOD + 1] = nullptr, int64 OutPendingUnload[VoxelLOD::MaxLOD + 1] = nullptr) const` | game | How far the resident set is from a settled one, in chunks: `Missing` window cells (not resident, not requested, not covered by a finer window) and `PendingUnload` residents (outside their own window plus the one chunk of slack the unload rule allows, or covered by a finer window). Both are kept for `UnloadDelay` seconds. |
| `int32 RunVolumeOverlapCheck() const` | game | Structural duplicate test: resident chunks sharing volume with finer resident chunks. `none` is the healthy verdict; offenders print with their LOD, whether they are inside their own window, and whether they survive only on unload slack. |
| `void RunNormalCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const` | game | Shading-quality pass, two independent columns. Stored vertex normal vs the area-weighted normal of the geometry that actually uses it (wound `Cross(P2 - P0, P1 - P0)`, the operand order that points *out* of the solid), plus the dihedral step over the mesh edges that share it; count of lattice-aligned normals; the `slope census` (`Z<=0.5 / Z<=0.25 / Z<=0` of the stored normals); and a `NormalCheck memory` line. Because `NormalSource 1` gives every triangle its own three vertices, the shared-vertex columns are zero there by construction, so the pass also runs a geometric census that pairs triangle edges by bit-exact endpoint position keys (`FVertexPosKey` / `FEdgePosKey`) and buckets them by dihedral angle (`<5 / 5-15 / >=15 deg`, mean), which is meaningful for every normal source. The census is a measurement of what the vegetation filter *would* reject — the vegetation pipeline is still not wired. |
| `void RunSeamCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 8) const` | game | The seam pass, the one that answers “is the shading continuous where two pieces of the surface meet”. Two censuses, both keyed on position bits: a **vertex** census (every position used more than once, categorised as intra-chunk regular-vs-slab, same-LOD chunk boundary, or LOD interface slab-vs-finer, with the intra-chunk one further tagged by which lattice plane it sits on — `pulled` crossing position vs `primary`/pinch position, tolerance 1/64 of an LOD0 voxel) and a **cross-mesh edge** census that reports the dihedral fold of the two faces next to the normal step, so a genuine geometric crease is not counted as a shading bug. Per category: step histogram (`<1 / 1-5 / 5-15 / >=15 deg`, mean, p50/p90/p99, max), bitwise-identical count, and the `attribution` line (`flat geometry`, `crease`, `flat geometry with normals >=15 deg apart`). A bitwise-identical pair is recorded as exactly 0.0 deg, which keeps `max` a strict identity test instead of an `acos` noise floor. It also tallies the resident meshes by `FVoxelMeshData::NormalSourceUsed`, because a resident set that mixes normal sources measures the migration and not the mesher. Verdict line: `SEAM NORMALS CONTINUOUS` or `SEAM NORMALS STEP` with the four acceptance readings. Both censuses are scoped and released before the next one starts: this runs on a settled world that is already holding its meshes, and the vertex census, the edge census and the 601-bucket-per-category histograms are the only memory it adds. |
| `void QueueSeamCheckAfterSelfTest(int32 MaxLODToCheck, int32 DetailReports)` | game | Queues one seam pass to run after the last scheduled self-test, on the same settled chunk set the watertight verdict was measured on. |
| `int32 RebuildResidentChunks()` | game | Drops and re-requests every resident chunk mesh — the debug entry for a change that only affects chunks meshed after it (`VoxelTerrain.NormalSource` being the one). Chunks it could not re-request are left in `RebuildPendingKeys` and retried by `ContinueResidentRebuild`. |
| `int32 ContinueResidentRebuild()` | game | One pass over `RebuildPendingKeys` — the chunks a rebuild could not re-request because they were being generated, or because a coarse chunk's finer voxel sources are not resident yet — and the follow-up passes it schedules (2 s apart, at most `RebuildRetriesMax`) while any of them is still waiting. Only the pending keys are touched on purpose: re-running the whole resident set would re-request the finer voxel data the coarse chunks are built from, so every pass would leave them deferred again. |
| `void ScheduleSelfTest(float DelaySeconds, int32 Runs, int32 MaxLodToCheck, int32 DetailReports = 0)` | game | `UFUNCTION(BlueprintCallable)`. Runs the self-test from `StreamTick` after a delay, so it lands on a world that has actually streamed in. `bAutoSelfTest` / `AutoSelfTestDelay` / `AutoSelfTestRuns` are the property-driven equivalent. |
| `void QueueNormalCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports)` | game | Queues one shading pass to run after the last scheduled self-test. |
| `void QueueDumpAfterSelfTest(const FDumpRequest& Request)` | game | Queues one cell / patch dump to run together with the scheduled self-test, i.e. against the same resident set the check just judged. |
| `void AddPendingViewMove(double DueTime, const FVector& Offset)` | game | Queues a move of the view target (the pawn or spectator the streaming anchor follows) for `StreamTick` to apply at `DueTime`. Every interesting streaming decision happens as the anchor crosses a chunk boundary, and a run started from a command line has no way to move a camera — this is how the travelling case gets measured. Console: `VoxelTerrain.AutoMoveView`. |
| `void RunBenchEdit(float RadiusWorldUnits, int32 Iterations)` | game | Carves and fills a sphere brush next to the view target and reports where the time went, read back from `FTransvoxelMesher::GetPartialTimings()`. |
| `void ScheduleBenchEdit(double DueTime, float RadiusWorldUnits, int32 Iterations)` | game | Defers `RunBenchEdit` to `DueTime` so the measurement is taken on a world that has streamed in instead of at startup, when nothing is resident. |
| `void ScheduleQuit(double DueTime)` | game | Ends the session at `DueTime` (`StreamTick` calls `GEngine->Exec("Quit")` and logs `AutoQuit: ending the session, N resident chunks`). `-ExecCmds` fires once at startup, the tests it queues run a minute and a half later, and the process then ticks forever — without a finish line a headless regression run has to be killed by the clock and its verdict is lost. Console: `VoxelTerrain.AutoQuit <delaySec>`. |
| `void DumpTransitionPatch(const FChunkKey& Key, int32 Face, int32 Cu0, int32 Cu1, int32 Cv0, int32 Cv1) const` | game | Prints what the transition layer of one chunk face sees for a window of its 64×64 transition cells: the nine full-resolution plane weights, the 9-bit case, the table class, the table's edge list, and the interpolated world position of every crossing. A crack reported by `RunWatertightCheck` can be replayed from this output in `Tools/tv_lod3.py`. |
| `void DumpChunkCells(const FChunkKey& Key, int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1) const` | game | Same for a window of a chunk's regular cells. |
| `void WaitForWorkerTasks(int32 TimeoutMs = 15000)` | game, private | Teardown barrier: blocks until `WorkerTasksInFlight` reaches 0, i.e. until every `GenerateChunk` / vegetation cook that this component dispatched has finished. Called from the `FWorldDelegates::OnWorldBeginTearDown` lambda (before `CleanupWorld` and the GC that would free the generator) and again from `EndPlay`. On timeout it logs `WaitForWorkerTasks: N worker task(s) still running after … s` and lets teardown continue rather than hanging. |
| `void ForgetRequestedChunk(const FChunkKey& Key)` | game, private | Clears one `RequestedChunks` record whose worker gave up before producing a result, posted from the worker with `AsyncTask(ENamedThreads::GameThread, …)`. Without it a never-generated chunk is never re-requested and its record keeps eating one slot of `MaxConcurrentChunkRequests`. Logs `ForgetRequestedChunk: …` at `Verbose`. |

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
| `SelfTestQuantumPerVoxel` | `int32` (default `1024`) | Vertex identity tolerance of the watertight check, in quantisation steps per LOD0 voxel; `VoxelTerrain.SelfTest` / `AutoSelfTest` set it from the console (`-1` = finest the region allows, `0` in `AutoSelfTest` = leave the current value alone). |
| `QuitDueTime` | `double` | Session end queued by `ScheduleQuit()`; negative means none queued. |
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
| `GlobalNoiseLayers`, `GlobalNoiseLayers3D` | `static TSharedPtr<TArray<FNoiseLayerData>>`, `static TSharedPtr<TArray<FNoiseLayer3DData>>` | Process-wide, published once per component by `LoadNoiseTextureData()` and shared by all chunks. Read them through `VoxelNoiseTables::Get()` (a per-thread snapshot, which is what `TexFbm2D` / `TexFbm3D` do) and replace them only with `VoxelNoiseTables::Publish()` — see the block below. |
| `FNoiseLayerData`, `FNoiseLayer3DData` | internal flattened float arrays + `Size` | Filled by the component. |

### `VoxelNoiseTables` (in `VoxelGenerator.h`) — the lifetime rule for those two statics

```cpp
namespace VoxelNoiseTables
{
    VOXELTERRAIN_API void Publish(
        TSharedPtr<TArray<UVoxelGenerator::FNoiseLayerData>> Layers2D,
        TSharedPtr<TArray<UVoxelGenerator::FNoiseLayer3DData>> Layers3D);
}
```

| Function | Thread | Notes |
|---|---|---|
| `Publish(Layers2D, Layers3D)` | game | The only supported way to replace the tables: swaps both halves under a lock and bumps a version counter. Every `UVoxelTerrainComponent::BeginPlay` publishes a new set, so a second terrain component (or a second PIE instance) republishes while other threads are still sampling the previous set. |
| `Get()` | any | Defined in `VoxelGenerator.cpp`, so it is not callable from another translation unit - it is what the plugin's own samplers use. What that means for a custom generator: reach the layers through `TexFbm2D` / `TexFbm3D` (which already read the snapshot) instead of touching the statics. It returns this thread's own snapshot (`Layers2D`, `Layers3D`) and refreshes it only when the published version changed - one relaxed `std::atomic` load per call, no reference counting in the sampling path - and the snapshot's own reference is what keeps the array a sample is walking alive. Not re-entrant: a caller holding the returned reference must not call `Get()` again before using it (the samplers do not recurse). |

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
    uint8             NormalSourceUsed; // which NormalSource meshed this chunk, recorded at mesh time
    void Reset();
    int32 NumTriangles() const;    // Indices.Num() / 3
};
```

Field meaning: `Positions` are already world-space coordinates; `UVs` are planar UVs (world XY / 400);
`Colors` are the vertex colours written by the mesher (biome / depth blend); `Bounds` is computed on
the worker thread. `NormalSourceUsed` is written by whoever meshed the chunk, so a report can say what
settings a resident set was actually built under instead of guessing from the cvar's current value.

### `VoxelVertexKey.h` — the identity every position-based pass shares

```cpp
struct FVertexPosKey   // bit pattern of a stored vertex position: uint32 X, Y, Z = AsUInt(float)
{
    static FVertexPosKey From(const FVector3f& P);
    bool operator==(const FVertexPosKey&) const;
    bool operator<(const FVertexPosKey&) const;   // canonical order, also the weld grouping order
    friend uint32 GetTypeHash(const FVertexPosKey&);  // each component scrambled before HashCombine
};

struct FEdgePosKey     // an undirected triangle edge: its two endpoint positions, canonically ordered
{
    FVertexPosKey A, B;
    bool operator==(const FEdgePosKey&) const;
    friend uint32 GetTypeHash(const FEdgePosKey&);
};
```

Three passes needed one definition of “the same vertex”, and they now share it: `ApplyFaceNormalsWelded`
(grouping the slots to weld), `RunSeamCheck` (censusing the positions a resident set uses more than
once, and pairing triangle edges across meshes) and `RunWatertightCheck` / `RunNormalCheck`'s geometric
census. Identity is the **bit pattern** of the position, not a comparison with a tolerance: a chunk and
its neighbour write one rounding of one double into their own vertex pools, so equal bits is what
watertightness means here, and two positions one float ulp apart are two keys — which is what a crack
is. `GetTypeHash` scrambles each component first because bit-exact lattice positions differ in the high
mantissa bits and are often zero in the low ones, while `HashCombine` mixes mostly the low ones. These
were the keys `RunWatertightCheck` kept in the anonymous namespace of `VoxelTerrainComponent.cpp` until
the mesher needed the same identity; they are file-scope rather than nested because MSVC will not resolve
a `friend GetTypeHash` declared inside a local class from another local class (C4813 / C2689).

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
    // VoxelTerrain.NormalSource (0 face / 1 flat face / 2 density gradient / 3 welded face).
    static EVoxelNormalSource GetNormalSource();
    static void SetNormalSource(EVoxelNormalSource InSource);

    // How mode 3 finds the duplicate positions (VoxelTerrain.NormalWeld: 0 hash / 1 sort / 2 auto).
    static EVoxelNormalWeldMethod GetNormalWeldMethod();

    // Full chunk (sweep over every regular cell of the padded grid) - used by streaming.
    // TransitionMask: one bit per face that has a finer resident neighbour; FineFaces: the
    // high-resolution samples of those faces (nullptr at LOD0). ChunkOriginL0: this chunk's corner
    // in the shared LOD0 lattice (VoxelLOD::L0OriginVector), folded into every vertex - Out is in
    // the component's space, the caller must not add the chunk origin afterwards.
    static void GenerateRegular(const FVoxelChunkData& Chunk, float VoxelSize, int32 LOD,
                               uint8 TransitionMask, const VoxelLOD::FTransitionFaceData* FineFaces,
                               const FIntVector& ChunkOriginL0, FVoxelMeshData& Out);

    // Transition slab covering face Face of a LOD > 0 chunk (Transvoxel 4.2 - 4.5). Appends to the
    // vertex pool GenerateRegular already filled, so the slab shares the chunk's vertices.
    static void GenerateTransitionFace(const FVoxelChunkData& Chunk,
                                      const VoxelLOD::FTransitionFaceData& FineFaces, int32 Face,
                                      uint8 TransitionMask, float VoxelSize, int32 LOD,
                                      const FIntVector& ChunkOriginL0, FVoxelMeshData& Out);

    // Only the cells inside [CellMin, CellMax] (chunk-local cell coordinates) - used after an edit.
    // Triangles outside the range are kept and the indices are remapped onto the kept vertices.
    // ChunkWorldOrigin (cm) maps the stored world-space vertices back to cell indices; ChunkOriginL0
    // puts the new crossings through the same arithmetic an untouched neighbour used for its half of
    // the shared edge.
    static void GenerateRegularPartial(const FVoxelChunkData& Chunk, float VoxelSize,
                                      const FVector3f& ChunkWorldOrigin, const FIntVector& ChunkOriginL0,
                                      const FIntVector& CellMin, const FIntVector& CellMax,
                                      FVoxelMeshData& InOut);

    // Normal passes over a range: FirstIndex / FirstVertex let a caller cover the whole mesh, only
    // an appended transition slab, or only the triangles a partial rebuild appended.
    static void ApplyFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex);
    static void ApplyFlatFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex);

    // Mode 3. Same votes as ApplyFaceNormals - the accumulation helper is shared, so the two passes
    // start from bitwise the same numbers - but every vertex slot whose position is bitwise equal to
    // another's gets the sum of all of them, written to each slot. Positions are grouped by
    // FVertexPosKey (VoxelVertexKey.h); the scratch is static thread_local because meshing runs on the
    // thread pool. FirstVertex / FirstIndex bound the range, so a caller can weld a whole chunk after
    // its slabs were appended rather than welding one face at a time.
    static void ApplyFaceNormalsWelded(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex,
                                       EVoxelNormalWeldMethod Method = EVoxelNormalWeldMethod::Auto);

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

Positions out of all three calls are absolute in the component's own space. Every crossing is solved by
`VoxelLOD::LatticeCrossPoint` on endpoints that were lifted into the shared LOD0 lattice by
`VoxelLOD::L0Global` with that chunk's `ChunkOriginL0`: one double expression, `VoxelSize` applied inside
it, one rounding to float at the final magnitude. Meshing chunk-local coordinates and letting the caller
add a float chunk offset afterwards was the second rounding: at the shipped 1/64-voxel tolerance both
halves of a seam still landed in the same bin, but under the strict 1/1024 probe a coarse vertex and its
fine twin ~740 m from the origin landed on opposite sides of a tolerance bin and read as a crack
(Troubleshooting §2.1, `VoxelLODUtil.h` in §8 below).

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

---

## 8. Lattice arithmetic — `VoxelLODUtil.h` (`namespace VoxelLOD`)

Pure arithmetic on the **LOD0 lattice**: every coordinate in this header is an integer number of LOD0
voxels ("L0 units"), an LOD is a shift, and nothing in it touches a `FVector3f`, a chunk map or the
component. It is the C++ mirror of `Tools/tv_lod3.py`, which meshes whole multi-LOD terrains with exact
rational arithmetic; change a rule here and the simulator has to be re-run.

The header opens with the seven **watertight rules** the mesher has to obey (a coarse chunk is dropped
only when fully covered, a face gets a transition layer only when all four finer chunks across it are
loaded, scaling is per lattice point and never per chunk or per axis, values on a transitioned plane
come from the fine samples, a transition cell has 13 table corners but 9 independent samples,
collapsed triangles are dropped). The functions below are those rules as code.

| Function | What it answers |
|---|---|
| `Step(LOD)`, `CoveredBaseChunks(LOD)`, `ChunkWorldSize(LOD)`, `VoxelWorldSize(LOD)` | Sizes: a LOD L chunk holds 64 cells of edge `2^L` L0 voxels and covers `2^L` LOD0 chunks per axis; the last two give the same in cm. |
| `AxisIndex/AxisBegin/AxisEnd(Key, Axis)`, `L0Origin(Key, Axis)`, `L0End(Key, Axis)`, `WorldOrigin(Key)` | Which L0 chunk range a chunk key addresses. A chunk key addresses its LOD, so a lattice position may only be compared with another chunk's after both are expressed in L0 units. |
| `LatticeLocalL0(I, J, K, Mask, LOD, Out[3])` | Rule 4: the L0 position of a chunk-local coarse lattice index. A boundary point is moved inward onto the half-resolution plane only when **every** face meeting at it is transitioned; if any face there is shared with a same-LOD neighbour it keeps its primary position, which is what makes two chunks agree on that point. `LOD == 0` returns `I * S` unchanged. |
| `TransitionWidthL0(LOD)` | Depth in L0 voxels of that inward move — `Step(LOD) >> 1`, i.e. one slab of one-cell-thick transition cells, which is also what lands the half-resolution face exactly on a coarse lattice plane. |
| `LatticeCrossPoint(const double A[3], const double B[3], int32 WA, int32 WB, double Scale = 1.0)` | The point at which the density between two lattice endpoints crosses zero, in one step: componentwise `(WB·A[i] − WA·B[i]) / (WB − WA) · Scale`, `WA`/`WB` the densities at `A`/`B` (kept attached to their own endpoint). Computed in double, `Scale` (pass `VoxelSize` for cm, `1.0` for a lattice position) applied inside the double, rounded to `float` exactly once. **Every mesher path — regular and transition — evaluates a crossing here and nowhere else**, which is what makes both sides of a seam store the same bits: the form is antisymmetric under `(A, WA) ↔ (B, WB)`, so walking the edge from either end gives the identical double and the identical float. Degenerate cases are exact rather than approximate: `WA == 0` returns `A`, `WB == 0` returns `B` (a crossing on a lattice point must not drift by an ulp), an equal pair returns the symmetric midpoint `(A + B) · 0.5 · Scale`, which the zero-area filter then removes. |
| `L0OriginVector(const FChunkKey& Key)` → `FIntVector`, `L0Global(const int32 Local[3], const FIntVector& Origin, double Out[3])` | The chunk corner in the shared LOD0 lattice, and the lift of chunk-local L0 indices into it. Both mesher paths do this **before** interpolating, so a seam is evaluated as one double and rounded once. |
| `FineFaceChunks(Key, Face, Out[4])`, `ComputeTransitionMask(Key, IsLoaded)`, `BuildFineFace(Key, Face, FineChunks, OutFaces)`, `PlaneWeight(Data, Lat, …)`, `FTransitionFaceData` / `FTransitionFineFace` | Which four finer chunks a coarse face needs, whether all four are resident (the mask bit), the 129×129 fine-lattice resampling of that face the mesher reads its boundary weights from, and the lookup of one plane sample from a coarse lattice index. |
| `CoarseNeighbour(Key, Face, OutKey)`, `BuildLODWindows`, `CoverageAlignment`, `AlignWindowForCoverage`, `WindowNestingMargin`, `EnsureNestingMargin`, `IsCoveredByFiner`, `FLODWindow`, `AxisAndSign`, `TangentAxes`, `FloorDiv/CeilDiv/AlignDown/AlignUp` | The streaming side: windows aligned to `2` in each LOD's own chunk units, the growth that keeps a coarse window a multiple of the finer one, the margin a coarse window must keep over the footprint of the level below (`EnsureNestingMargin` grows it in alignment steps, `WindowNestingMargin` reports it), coverage of a coarse chunk by finer windows, and the integer arithmetic those decisions need. Described with the streaming rules in `Architecture_and_Performance_en.md` §2 and measured in §7. |

Why `LatticeCrossPoint` + `L0Global` are one rule and not two: two chunks meeting at an LOD seam hold the
same world point as *different* chunk-local numbers, so sharing the solver is only half the job. Lifted
into L0 units the endpoints are the same integers, the weights are the same `int8` values (rule 5: a
transitioned plane is sampled from the fine chunk on both sides), and both sides therefore evaluate the
same double and store the same float. The other half is that the solver must not care which end it started
from: the previous `t = -WA / (WB - WA)` followed by `A + t·(B - A)` is not symmetric in its arguments and
the two directions differed by an ulp of `t`, ~1e-6 cm. Measured effect: Troubleshooting §2.1 — the shipped
1/64 verdict is unchanged (9 201 020 / 13 555 247 / 22 199 875 internal edges), the 1/1024 verdict is
unchanged (9 201 072 / 13 555 326 / 22 199 935), and the finest probe the 32-bit keys allow
(`SelfTestQuantumPerVoxel = -1`, 1/419430 voxel) now gives the same watertight counts as 1/1024.

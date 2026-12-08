// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "Components/PrimitiveComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Containers/Ticker.h"
#include "VoxelMeshData.h"
#include "VoxelChunkData.h"
#include "VoxelTypes.h"
#include "VoxelLODUtil.h"
#include "Engine/VolumeTexture.h" 
#include "Containers/CircularQueue.h"
#include <atomic>                        // std::atomic<int32> for WorkerTasksInFlight
#include "VoxelTerrainComponent.generated.h"

class UVoxelGenerator;
class UMaterialInterface;
class FVoxelSceneProxy;
class UTexture2D;
class UProceduralMeshComponent;

/**
 * One 2D noise layer used by the voxel generator.
 *
 * The texture is sampled on the CPU (see UVoxelTerrainComponent::LoadNoiseTextureData),
 * converted to a float array once at BeginPlay and then shared with the generator
 * through UVoxelGenerator::GlobalNoiseLayers. All chunks read the same cached data,
 * so changing this at runtime has no effect until the component is restarted.
 */
USTRUCT(BlueprintType)
struct FVoxelNoiseLayerInfo
{
    GENERATED_BODY()

    /** Source texture. Must be square and at least 4x4; G8 / BGRA8 / RGBA8 are supported. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    TObjectPtr<UTexture2D> Texture = nullptr;

    /** How many times the texture is repeated over the noise domain. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    float Frequency = 1.0f;

    /** Contribution of this layer to the final density value. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    float Amplitude = 1.0f;

    /** UV offset applied before sampling, useful to de-correlate layers. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    FVector2D Offset = FVector2D::ZeroVector;
};

/**
 * One 3D (volume) noise layer used by the voxel generator.
 *
 * Same pipeline as FVoxelNoiseLayerInfo but sampled from a UVolumeTexture, so the
 * data is cubic (SizeX == SizeY == SizeZ) and feeds 3D density / cave shapes.
 */
USTRUCT(BlueprintType)
struct FVoxelNoiseLayer3DInfo
{
    GENERATED_BODY()

    /** Source volume texture. Must be cubic and at least 4^3. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    TObjectPtr<UVolumeTexture> Texture = nullptr;

    /** How many times the volume is repeated over the noise domain. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    float Frequency = 1.0f;

    /** Contribution of this layer to the final density value. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    float Amplitude = 1.0f;

    /** XYZ offset applied before sampling. */
    UPROPERTY(EditAnywhere, Category = "Noise")
    FVector Offset = FVector::ZeroVector;
};

/**
 * Vegetation rule for one species.
 *
 * A vertex of a generated chunk becomes a candidate for this species when the biome
 * texture (BiomeTexture) at that XY position decodes to an ID inside [MinID, MaxID].
 * Candidates then pass a deterministic per-vertex density test, and finally a
 * radius-based overlap rejection so plants do not intersect each other.
 *
 * Several configs may share the same ID range to mix species in one biome.
 */
USTRUCT(BlueprintType)
struct FVoxelVegetationConfig
{
    GENERATED_BODY()

    /** Biome id range this species may spawn in; several configs may share a range to mix species. */
    UPROPERTY(EditAnywhere, Category = "Vegetation")
    float MinID = 0.f;

    UPROPERTY(EditAnywhere, Category = "Vegetation")
    float MaxID = 130.f;

    /** Mesh spawned for every accepted instance. */
    UPROPERTY(EditAnywhere, Category = "Vegetation")
    TObjectPtr<UStaticMesh> Mesh = nullptr;

    /** Probability (0..1) that a candidate vertex actually spawns an instance. */
    UPROPERTY(EditAnywhere, Category = "Vegetation")
    float Density = 0.05f;

    UPROPERTY(EditAnywhere, Category = "Vegetation")
    float PlaceRadius = 100.f; // minimum distance between two instances, avoids overlap

    /** Random uniform scale range applied per instance. */
    UPROPERTY(EditAnywhere, Category = "Vegetation")
    float MinScale = 0.8f;

    UPROPERTY(EditAnywhere, Category = "Vegetation")
    float MaxScale = 1.2f;
};


/**
 * Voxel terrain component.
 *
 * Owns the whole runtime pipeline of a chunked, streamed voxel terrain:
 *
 *   1. Streaming      - StreamTick() (a ~0.16s core ticker) requests chunks around the
 *                       local pawn and evicts chunks that left the radius.
 *   2. Generation     - SpawnChunkAsyncTask() runs voxel generation + Transvoxel meshing
 *                       on the thread pool, then hands the result back on the game thread
 *                       via OnChunkGenerated().
 *   3. Rendering      - The result is forwarded to FVoxelSceneProxy on the render thread;
 *                       this component itself only keeps CPU-side copies for editing.
 *   4. Editing        - ApplyEdit() stamps a sphere brush into the cached voxel data of
 *                       the touched chunks and rebuilds them synchronously.
 *   5. Collision      - A pool of UProceduralMeshComponent is recycled by
 *                       ProcessCollisionQueue() (a ~0.33s core ticker) around the pawn.
 *   6. Vegetation     - Optional, driven by a biome texture + FVoxelVegetationConfig list,
 *                       instanced through a pool of UHierarchicalInstancedStaticMeshComponent.
 *
 * Threading contract: every TMap / TSet member below is owned by the game thread.
 * Background tasks only ever read data that was captured by value / shared pointer,
 * and always re-enter through AsyncTask(ENamedThreads::GameThread, ...).
 */
UCLASS(ClassGroup = Voxel, Blueprintable, meta = (BlueprintSpawnableComponent))
class VOXELTERRAIN_API UVoxelTerrainComponent : public UPrimitiveComponent
{
    GENERATED_BODY()

public:
    UVoxelTerrainComponent();

    /** Material used by FVoxelSceneProxy for every chunk. Falls back to the engine default surface material. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel")
    TObjectPtr<UMaterialInterface> TerrainMaterial;

    /**
     * Load radius along X/Y, expressed in LOD0 chunks (square footprint around the pawn).
     *
     * 4, not the 8 the first LOD builds used. An LOD0 chunk is 64 m of 1 m voxels, so a radius of 8 is
     * 512-768 m of full detail - far past what the eye resolves, and it was the single biggest term in the
     * draw volume. Measured on the shipped map, `-game`, with the surface window settled and then with the
     * camera moved to -470 m:
     *   8 2 2 : 5 324 resident chunks, 14.12 M triangles at the surface / 17.30 M at -470 m, 124-127 fps and 108-109 fps
     *   4 1 2 : 2 004 resident chunks,  6.19 M triangles at the surface /  8.69 M at -470 m, 148-149 fps and 156-158 fps
     *   4 1 3 : 3 240 resident chunks, 12.05 M triangles at the surface / 14.89 M at -470 m, 140-144 fps and 128-129 fps
     * The area outside the LOD0 window is not lost, it is covered by LOD1/LOD2, which cost about a quarter of
     * the triangles per unit of terrain surface (an LOD-L chunk is 2^L times wider and 2^L times coarser, so
     * a chunk with geometry costs about the same at every LOD - `Terrain draw volume by LOD` prints it).
     * What 4 1 2 gives up is outer view distance along X/Y: 1 280 m instead of 1 536 m. Put the old reach back
     * with `LODShellChunks` 3 (`4 1 3` above) - that row also shows why `LODShellChunks` is the expensive knob:
     * every coarser shell grows by it, and a coarse chunk with geometry is ~10 K triangles. Watertight in all
     * three configurations (`AutoSelfTest`). Runtime switch for A/B: `VoxelTerrain.StreamRadius <xy> <z> <shell>`.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|LOD", meta = (DisplayName = "LOD0 Radius XY (Chunks)"))
    int32 LOD0RadiusChunksXY = 4;

    /**
     * Load radius along Z, expressed in LOD0 chunks (vertical slab around the pawn).
     *
     * 1: the LOD0 slab is one chunk above and below the camera chunk, and everything deeper or higher is
     * covered by the coarser windows. This is the change that fixes the frame rate drop when the camera goes
     * down - underground a fine window is surrounded by terrain on every side, and the old 2-chunk slab put
     * the most expensive chunks exactly where the draw volume was worst.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|LOD", meta = (DisplayName = "LOD0 Radius Z (Chunks)"))
    int32 LOD0RadiusChunksZ = 1;

    /** Grace period (seconds) a chunk must stay outside the unload radius before it is evicted. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel")
    float UnloadDelay = 2.0f;

    /**
     * Highest LOD streaming is allowed to use. 0 reproduces the single-LOD behaviour.
     * A LOD L chunk covers a 2^L cube of LOD0 chunks, so this trades triangles for draw
     * calls in the outer shells. The rules that keep the shells watertight (aligned windows,
     * a nesting margin over the level below, fully covered chunks dropped, four finer chunks per
     * transitioned face, per-lattice-point primary/secondary positions) are documented in VoxelLODUtil.h.
     * Streaming to VoxelLOD::MaxLOD (3) is measured watertight since MinNestingMarginChunks exists:
     * `4 1 1 2 3` puts the outer edge 4 096 m across for 1 517 resident chunks at 131 fps deep, which is
     * more range and less frame rate than shipping shell 2 (Architecture_and_Performance §7).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|LOD", meta = (DisplayName = "Max Streaming LOD", ClampMin = "0", ClampMax = "3"))
    int32 StreamingMaxLOD = 2;

    /**
     * Extra thickness added to every LOD shell, in that shell's own chunk units. This is the outer-range
     * knob, not the watertightness knob: MinNestingMarginChunks is what guarantees a level interface exists,
     * so a shell of 1 is watertight too and only sees less (2 048 m across where a shell of 2 sees 2 560 m).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|LOD", meta = (DisplayName = "LOD Shell Thickness", ClampMin = "1", ClampMax = "8"))
    int32 LODShellChunks = 2;

    /**
     * Which coverage-alignment rule the LOD windows are rounded with: 0 = two chunks per level
     * (VoxelLOD::CoverageAlignment), 1 = the older 2^(MaxLOD-LOD) rounding. Both keep a window bound
     * from falling inside a coarser chunk; mode 1 only does it by rounding the fine windows far more,
     * which costs resident chunks. Not a tuning knob - it exists so a window policy can be measured
     * against the rule it replaces (`VoxelTerrain.AlignPolicy 1`).
     */
    int32 CoverageAlignMode = 0;

    /**
     * How many chunks of its own a LOD window must keep between itself and the window of the level below,
     * on every side (VoxelLOD::EnsureNestingMargin). 1 is the watertight minimum: it is what guarantees a
     * resident LOD-L chunk always has an LOD-(L-1) neighbour to stitch a transition face against, which a
     * shell count alone does not promise once the coverage rule starts dropping covered chunks. 0 restores
     * the older behaviour - a window is only aligned, never grown for margin - and exists to measure the
     * difference (`VoxelTerrain.NestingMargin 0`), not for shipping.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|LOD", meta = (DisplayName = "Nesting Margin Chunks", ClampMin = "0", ClampMax = "4"))
    int32 MinNestingMarginChunks = 1;

    /**
     * Streaming memory governor.
     *
     * Streaming is the only part of the plugin whose footprint grows with the world: every resident
     * chunk costs its voxel cache (see FVoxel), its CPU-side mesh and a GPU-side copy of that mesh,
     * and the windows as configured settle at several thousand resident chunks. On a machine that
     * cannot hold them the process does not degrade, it dies in FMemory::Malloc with
     * "Ran out of memory allocating N bytes" (GenericPlatformMemory.cpp), usually on the render
     * thread while a chunk's vertex buffer is being created.
     *
     * With the guard on, every StreamTick reads what the operating system still has to give
     * (FPlatformMemory::GetStats: commit headroom - the page file limit minus what every process has
     * committed - and physical headroom, which is reported alongside it but never acts on another
     * process's working set) and, when the commit headroom falls under MemoryGuardReserveMB, streams at a
     * smaller setting instead of asking for more chunks. It gives up the cheapest geometry first: the
     * outermost LOD shell, then the next one, and only after every shell is gone does it start trimming the
     * window radii. Whatever it gives up is reclaimed immediately, without the UnloadDelay grace period,
     * because reclaiming it is the point.
     *
     * The commit headroom test already carries the "is it the terrain's fault" question: headroom is what
     * is left after the engine baseline and the terrain have taken their share, so a terrain small enough
     * to fit cannot make the test fire, and a shortage caused by something else cannot be fixed by emptying
     * the world either. See UpdateStreamingMemoryGuard for the arithmetic.
     *
     * Turn it off only to reproduce a fixed resident set (a regression baseline); see
     * VoxelTerrain.MemoryGuard, VoxelTerrain.MemoryReserve and VoxelTerrain.MemoryStats.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Streaming", meta = (DisplayName = "Streaming Memory Guard"))
    bool bStreamingMemoryGuard = true;

    /**
     * How much commit (MB) the guard insists on leaving unspent after the terrain has taken what it wants:
     * the editor, the renderer, the collision cooking, the transient spikes of a chunk generation and a
     * diagnostic pass are all inside this reserve - VoxelTerrain.AutoSelfTest's watertight pass holds
     * ~22 million edge records at the shipped windows, which is what several of the crash reports under
     * Saved/Crashes were allocating when they died. Compare it against VoxelTerrain.MemoryStats, and see
     * VoxelTerrain.MemoryReserve to change it at runtime.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Streaming", meta = (DisplayName = "Memory Guard Reserve (MB)", ClampMin = "128", ClampMax = "16384"))
    int32 MemoryGuardReserveMB = 768;

    /**
     * Hard ceiling on resident chunks, independent of how much memory the system reports
     * (0 = no ceiling, the OS headroom alone decides). One LOD0 chunk costs its voxel cache
     * (300 763 x sizeof(FVoxel)) plus 18 KB of surface grid plus its mesh.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Streaming", meta = (DisplayName = "Max Resident Chunks", ClampMin = "0"))
    int32 MaxResidentChunks = 0;

    /**
     * Upper bound on chunk tasks in flight at once. Every one of them holds a 300 763-sample voxel
     * grid, a mesh being built and the shared voxel grids of the finer chunks it is matching seams
     * against, so an unbounded dispatch queue is a transient memory spike on top of the resident set
     * - and a thread pool that is already busy makes that queue grow.
     *
     * This is also the number that decides how fast a cold terrain loads: each streaming tick (0.16 s)
     * dispatches whatever this queue can still hold, so the cap is both the memory ceiling and the
     * throughput valve - a saturated pool throttles itself back to zero headroom. The cap, not a
     * per-tick count, is what the load time is measured against: 64 feeds eight cores on an 8-core
     * machine; a machine with more cores needs a bigger cap to fill them.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Streaming", meta = (DisplayName = "Max Concurrent Chunk Requests", ClampMin = "1"))
    int32 MaxConcurrentChunkRequests = 64;

    /**
     * Re-mesh a resident chunk **in place**: keep the mesh that is on screen while its replacement is
     * being generated and overwrite it when the result lands, instead of dropping the chunk first.
     *
     * What it fixes is real and measured: a re-queued chunk used to be torn down first, so a chunk whose
     * transition mask changed (a finer neighbour arrived or was evicted) sat empty for the whole worker
     * task - 206-382 ms per chunk and 24-72 chunks per 5 s window while the view travelled one chunk every
     * 5 s (`Saved/Logs/watertight_inplace0.log`). On, that column is 0 while the same re-meshes still run.
     *
     * It is shipped **off**, because the same run with it on leaves the resident set not watertight
     * (`Saved/Logs/diag_gate_mode1.log`: LOD<=1 `cracks=7835 overlaps=15`, LOD<=2 `cracks=15996 overlaps=34`,
     * concentrated in 40 LOD1 chunks, while `RemeshInPlace 0` in the same scenario is RESULT WATERTIGHT at
     * every level). The two explanations that would make it safe are both measured out: every resident coarse
     * chunk's stored transition mask agrees with its neighbours (`SelfTest mask agreement: 1590 coarse resident
     * meshes all match their neighbours' mask`), and every in-place re-mesh regenerates its voxel lattice
     * bitwise identically (`0 of them changed the lattice a coarser chunk is meshed against`). So a coarse
     * chunk is keeping a mesh whose seam no longer matches the finer neighbour standing beside it, with both
     * the mask and the samples claiming it should. Until that is understood, the teardown path is what keeps
     * the watertight promise.
     *
     * Switchable live for the A/B with `VoxelTerrain.RemeshInPlace [0|1]`; the census that produced those
     * numbers (`StreamDiag coverage gaps`, `SelfTest mask agreement`, the `RemeshInPlace:` lattice comparison)
     * stays in the build.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Streaming", meta = (DisplayName = "Replace Chunk Mesh In Place"))
    bool bReplaceChunkMeshInPlace = false;

    /**
     * Fill the world coarse first instead of fine first.
     *
     * A coarse chunk normally waits for the finer neighbour it would have to build a transition band
     * against: meshing against a half-finished boundary used to buy a mesh that the mask change threw away
     * a few ticks later. Waiting is free for the watertight contract, but it also postpones the coarse
     * chunk's own voxel sampling, so the far ring appears only after the near rings are done - on a cold
     * load that is several seconds of distant terrain missing.
     *
     * With this on, a coarse chunk is generated and meshed at once, band-less where its finer neighbours do
     * not exist yet, and re-meshed in place when they land. Nothing is ever drawn with a hole in it: the
     * far region shows coarse terrain first and is refined without disappearing.
     * Default off - the wait is cheaper in CPU, and a level that is already loaded is the common case.
     */
    bool bCoarseCoverFirst = false;

    /** Master switch for the ProceduralMesh collision pool. When off, ProcessCollisionQueue() releases everything. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel")
    bool bGenerateCollision = true;

    /** Half-extent (in chunks) of the box kept collidable around the pawn. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Collision")
    FIntVector CollisionRadius = FIntVector(1, 1, 1);

    /**
     * How many chunks an edit is allowed to re-cook collision for in one streaming tick.
     *
     * Rebuilding a chunk's ProceduralMesh section (and with it its physics body) is the single most
     * expensive part of an edit - measured ~1.0 ms per re-meshed chunk, more than the re-meshing itself.
     * Doing it inside ApplyEdit() means a burst of clicks pays for every touched chunk back to back in a
     * single frame (16 bench edits cost ~31 ms of game thread there, one 75 ms frame in the CSV profiler).
     * Edits therefore only mark the chunks they touched as dirty, and the streaming tick re-cooks this many
     * of them per tick, which spreads the same work over a few frames instead of stacking it into one.
     * Raise it towards the number of chunks one edit can touch (~9 at a 3 m brush) to get the old
     * same-frame behaviour back; VoxelTerrain.CollisionRebuildsPerTick changes it at runtime.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel|Collision", meta = (DisplayName = "Collision Rebuilds Per Tick", ClampMin = "1", ClampMax = "64"))
    int32 CollisionRebuildsPerTick = 3;

    /** How many edited chunks are waiting for their collision section to be re-cooked. */
    int32 GetDirtyCollisionChunkCount() const { return DirtyCollisionChunks.Num(); }

    /**
     * Stamps a sphere brush into the terrain.
     *
     * Writes an SDF-derived weight into the cached voxel data (ChunkVoxelData) of every
     * chunk overlapping the brush, including a one-voxel halo in the 26 neighbours, then
     * synchronously re-meshes the touched chunks, pushes them to the scene proxy and
     * refreshes their ProceduralMesh collision section.
     *
     * @param WorldPos  Brush centre in world space.
     * @param Radius    Brush radius in world units.
     * @param bIsAdd    true  -> add solid material (weight takes the min),
     *                  false -> carve material away (weight takes the max).
     *
     * Runs on the game thread. Chunks that are not loaded yet are skipped, so editing
     * far away from the streaming radius is a no-op.
     */
    UFUNCTION(BlueprintCallable, Category = "Voxel")
    void ApplyEdit(const FVector& WorldPos, float Radius, bool bIsAdd);

    virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
    virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
    virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;

protected:
    /** Creates the generator instance, loads noise / biome textures, prewarms both pools and installs the two core tickers. */
    virtual void BeginPlay() override;

    /** Removes both core tickers and destroys every pooled collision component. */
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;

public:
    // ==================== Core logic ====================

    /**
     * Converts a world position to the integer coordinate of the LOD0 chunk containing it.
     * Uses floor division, so negative coordinates map correctly.
     */
    FIntVector WorldToBaseChunk(const FVector& WorldPos) const;


    /**
     * Streaming heartbeat of the voxel terrain. Driven by a repeating core ticker (~0.16s),
     * NOT by per-frame tick. Each call:
     *   1. Flushes chunks that finished generating while the scene proxy was still null.
     *   2. Gathers every not-yet-requested chunk inside LOD0RadiusChunksXY / LOD0RadiusChunksZ
     *      around the local pawn, sorts them by distance, and dispatches chunk generation tasks:
     *      each LOD gets whatever the in-flight queue can still hold, less a reservation for the
     *      coarser shells, with a per-LOD floor that scales with pawn speed. A chunk whose finer
     *      neighbours are not finished yet is left for the next tick, so a coarse chunk is only ever
     *      meshed against the geometry its seam has to match. When the memory guard is on, nothing
     *      is dispatched at any LOD.
     *   3. Evicts chunks that left the unload radius (load radius + 1) and have been idle
     *      longer than UnloadDelay, releasing their voxel cache, collision proxy and
     *      render-thread resources.
     *
     * Overridable in Blueprint: call Parent: StreamTick to keep the default load/unload
     * behaviour and hook your own logic (per-tick budget, debug visualisation)
     * around it.
     */
    UFUNCTION(BlueprintNativeEvent, Category = "Voxel|Streaming")
    void StreamTick();


    //void FlushPendingPushToSceneProxy();


    /**
     * Game-thread completion callback of SpawnChunkAsyncTask().
     *
     * Drops the result when Version no longer matches ChunkVersions (an edit happened
     * while the task was in flight, the synchronous rebuild wins), otherwise stores the
     * mesh in ChunkMeshes, the voxel cache in ChunkVoxelData, grows LocalBounds and
     * forwards the mesh to FVoxelSceneProxy on the render thread.
     *
     * @param Key      Chunk the payload belongs to.
     * @param Mesh     Meshed chunk produced on the thread pool (shared, thread-safe).
     * @param VoxelData Raw density data kept for later ApplyEdit() reads.
     * @param Version  Version the task was started with; used for staleness rejection.
     */
     // Streaming completion callback: 4 parameters (VoxelData included)
    void OnChunkGenerated(
        FChunkKey Key,
        TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh,
        TSharedPtr<FVoxelChunkData> VoxelData,
        int32 Version);

    /**
     * What a chunk needs from its finer neighbours to be meshed watertight, snapshotted on the
     * game thread so the worker never touches streaming state.
     */
    struct FChunkMeshJob
    {
        static constexpr int32 NumFaces = 6;   // VoxelLOD::FaceCount

        /** Bit per face: all four LOD-(L-1) chunks across that face are resident. */
        uint8 TransitionMask = 0;

        /** Resident finer chunks, deduplicated (one chunk can serve several faces). */
        TArray<FChunkKey> SourceKeys;
        TArray<TSharedPtr<FVoxelChunkData>> Sources;

        /** Index into Sources / SourceKeys for the four chunks of each face, -1 when absent. */
        int32 FaceSource[NumFaces][4];

        FChunkMeshJob()
        {
            for (int32 f = 0; f < NumFaces; ++f)
            {
                for (int32 i = 0; i < 4; ++i) FaceSource[f][i] = -1;
            }
        }
    };

    // Streaming: dispatch one chunk to the background pool
    /**
     * Dispatches one chunk to the thread pool.
     *
     * Background work: UVoxelGenerator::GenerateChunk -> FTransvoxelMesher::GenerateRegular
     * (+ GenerateTransitionFace for every face of Job); the mesher writes positions in this
     * component's space, so what is left here is planar UVs + bounds. The resulting mesh and voxel
     * data are then marshalled back to the game thread and delivered to OnChunkGenerated(). Holds
     * only weak pointers to this component and the generator, so an in-flight task becomes a no-op
     * if the component dies first.
     *
     * @param Job  Transition sources snapshotted on the game thread (null for LOD0).
     */
    void SpawnChunkAsyncTask(const FChunkKey& Key, int32 CurrentVersion,
        const TSharedPtr<FChunkMeshJob>& Job = nullptr);

    /**
     * Builds the transition job of one chunk from the resident voxel cache. Returns false when
     * a finer chunk it needs is still in flight: meshing before that lands would open a seam
     * that has to be re-meshed, so the request is simply deferred one tick.
     */
    bool BuildChunkMeshJob(const FChunkKey& Key, FChunkMeshJob& OutJob) const;

    /** Re-requests every loaded LOD > 0 chunk whose transition mask has since changed. */
    int32 RebuildChunksWithChangedTransitionMask();

    /** Transition mask a chunk would get from the currently resident voxel cache. */
    uint8 TransitionMaskFor(const FChunkKey& Key) const;

    /** Drops and re-requests loaded LOD > 0 chunks overlapping a LOD0 voxel box (edits). */
    void InvalidateCoarseChunksInBox(const FIntVector& MinGrid, const FIntVector& MaxGrid);
    /**
     * Drop a resident chunk mesh and request its replacement.
     *
     * Returns false when the replacement could not be requested yet - the chunk is already being
     * generated, or a coarse chunk whose finer voxel sources are still in flight. In the second case the
     * mesh that is already there is deliberately kept rather than leaving a hole for a frame, so the
     * caller has to try again later.
     */
    bool RequeueChunk(const FChunkKey& Key);

    /**
     * Replace a resident chunk mesh without removing it first.
     *
     * The old mesh - its render resources and its collision - stays exactly where it is while the
     * replacement is being generated, and the arrival overwrites it in place. This is the no-flicker path
     * for a re-mesh that only changes *how* a chunk is tessellated: a transition mask changed by a finer
     * neighbour arriving, an edit, or a rebuild after VoxelTerrain.NormalSource changed. The alternative
     * (RequeueChunk) tears the chunk down first, which leaves a whole chunk - 64 m of terrain at LOD1 -
     * with nothing drawn in it for the duration of the worker task.
     *
     * Returns false when the replacement could not be requested yet, in which case nothing was touched.
     */
    bool RemeshResidentChunkInPlace(const FChunkKey& Key);

    /**
     * Coverage-gap census: a chunk that is wanted and has no geometry is timed, and the duration is
     * reported when its mesh arrives. Two causes are counted apart because they have different fixes:
     * a chunk that has never existed (generation latency) and a chunk that was torn down to be re-meshed.
     */
    void NoteChunkGeometryAbsent(const FChunkKey& Key, double Now, bool bTornDown);
    void NoteChunkGeometryArrived(const FChunkKey& Key, double Now, bool bWasTornDownForRemesh);

    /**
     * Streaming footprint, in bytes: the CPU side of what is resident (voxel caches + mesh copies)
     * plus the counts the streaming pass is currently committed to.
     */
    struct FStreamingFootprint
    {
        int32 ResidentChunks = 0;
        int32 InFlightChunks = 0;
        int64 VoxelBytes = 0;
        int64 MeshBytes = 0;
        int64 TotalBytes = 0;

        // Draw volume, counted here because this already walks ChunkMeshes for the byte total. Frame rate
        // in this project is limited by how much geometry the resident set puts on the GPU, so a fps number
        // is only interpretable next to a triangle number: the same 5324 chunks are 0 triangles in the sky
        // and ~20 M triangles under the surface.
        int32 ChunksWithGeometry = 0;
        int64 ResidentTriangles = 0;
        // The same numbers split by LOD. Shrinking the LOD0 window moves area to LOD1/LOD2, and whether that
        // was a win is decided by where the triangles ended up: a chunk with geometry costs roughly the same
        // at every LOD (an LOD-L chunk is 2^L times wider and 2^L times coarser), so the only thing that
        // changes the total is how much terrain surface is covered by which LOD.
        int32 ChunksWithGeometryByLOD[VoxelLOD::MaxLOD + 1] = {0};
        int64 ResidentTrianglesByLOD[VoxelLOD::MaxLOD + 1] = {0};
    };

    /**
     * What the resident set costs right now, measured from the arrays themselves
     * (FVoxelChunkData::GetAllocatedBytes / FVoxelMeshData::GetAllocatedBytes), not estimated from
     * a chunk count. Cheap enough to run every tick: it walks the two maps, a few thousand additions.
     */
    FStreamingFootprint EstimateStreamingFootprint() const;

    /**
     * What the operating system can still hand out: commit headroom (the page file limit minus what
     * every process has committed) and physical headroom. FPlatformMemory::GetStats reports the
     * system-wide values, which is what the OOM in GenericPlatformMemory.cpp is decided by.
     */
    void QueryMemoryHeadroom(int64& OutCommitFreeBytes, int64& OutPhysicalFreeBytes) const;

    /** What the guard decided this tick - see UpdateStreamingMemoryGuard below. */
    struct FGuardDecision
    {
        /** The terrain's own holding is what stands between the process and its commit limit. */
        bool bCommitTight = false;
        /** MaxResidentChunks was reached, whatever the headroom says. */
        bool bOverChunkCap = false;
        /** Do not ask for another chunk this tick. */
        bool bBlockRequests = false;
    };

    /**
     * Streaming memory governor step. Moves the cut level one step up when the terrain's holding is what
     * is standing between the process and its commit limit (or MaxResidentChunks is exceeded) and one step
     * back down once the headroom has recovered with margin, with a cooldown on both directions so they
     * cannot fight each other every tick. A cut level of k drops the k outermost LOD shells; levels past
     * VoxelLOD::MaxLOD start trimming one chunk off every window radius.
     *
     * Returns what it decided, because the request gate in StreamTick has to use the same rule the cut
     * ladder uses: a gate stricter than the ladder stops the set recovering after a cut, and a guard that
     * cuts below its own window while refusing to refill it leaves a handful of chunks where the
     * properties asked for hundreds.
     */
    FGuardDecision UpdateStreamingMemoryGuard(double Now, int32 MaxLod,
        const FStreamingFootprint& Footprint, int64 CommitFreeBytes, int64 PhysicalFreeBytes);

    /** Debug: log the resident footprint, the OS headroom and what the guard is doing (VoxelTerrain.MemoryStats). */
    void ReportStreamingMemory() const;

    /** Debug: switch the governor on or off and drop any cut it applied (VoxelTerrain.MemoryGuard). */
    void SetStreamingMemoryGuard(bool bEnable);

    /**
     * True when a chunk key lies inside the window the streaming pass built on its last tick, at that
     * chunk's own LOD. Used to skip work for chunks the governor has already decided to reclaim.
     */
    bool IsInStreamingWindow(const FChunkKey& Key) const;

    /**
     * The coverage windows of one configuration, in absolute chunk indices: BuildLODWindows from the radii,
     * re-anchored on the view position, then AlignWindowForCoverage. StreamTick builds them every tick and
     * the AlignPolicy diagnostic builds them the same way, so what a diagnostic prints is what the streaming
     * pass would actually use - the two cannot drift apart.
     */
    TArray<VoxelLOD::FLODWindow> BuildCoverageWindows(
        int32 RadiusXY, int32 RadiusZ, int32 Shell, int32 MaxLod,
        const FVector& ViewWorldPos, int32 AlignMode) const;

    /**
     * Drops and re-requests every resident chunk mesh. Debug entry for a change that only
     * affects chunks meshed after it - VoxelTerrain.NormalSource being the one.
     *
     * One call is usually not enough: a chunk that is already being generated cannot be re-requested,
     * and a coarse chunk whose finer voxel sources are in flight keeps its mesh instead of opening a
     * hole. Both are re-attempted by the follow-up passes this schedules for itself (see RebuildRetriesLeft).
     */
    int32 RebuildResidentChunks();

    /**
     * One pass over RebuildPendingKeys - the chunks a rebuild could not re-request yet - and the follow-up
     * passes it schedules while any of them is still waiting. Only these keys are touched, so the finer
     * voxel data a coarse chunk needs is left alone and can settle.
     */
    int32 ContinueResidentRebuild();

    TSet<FChunkKey> RebuildPendingKeys;
    /**
     * Debug: runs the manifold / watertight check over every resident chunk mesh, the same
     * test Tools/tv_lod3.py runs offline. Also reachable from the console as
     * VoxelTerrain.SelfTest. Returns the number of problem edges (0 when watertight).
     */
    UFUNCTION(BlueprintCallable, Category = "Voxel|Debug")
    int32 SelfTestWatertight() const;

    /** Same check restricted to chunks with LOD <= MaxLODToCheck (0 = LOD0 only). */
    int32 RunWatertightCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const;

    /**
     * How far the resident set is from a settled one, in chunks. Two kinds are counted:
     *   Missing       - a window cell that nothing meshes: not resident, not requested, not covered
     *                   by a finer window.
     *   PendingUnload - a resident chunk its own LOD window no longer wants (outside the window plus
     *                   the one chunk of slack the unload rule allows), or a coarse chunk that a finer
     *                   window now covers. Both are kept for `UnloadDelay` seconds before they go.
     * RunWatertightCheck labels a BROKEN verdict with this, so an unsettled streaming state is not
     * read as a mesh defect.
     */
    int64 CountUnsettledChunks(int32 MaxLODToCheck,
                               int64 OutMissing[VoxelLOD::MaxLOD + 1] = nullptr,
                               int64 OutPendingUnload[VoxelLOD::MaxLOD + 1] = nullptr) const;

    /**
     * Shading-quality pass. For every resident chunk mesh it measures
     *  - the angle between a stored vertex normal and the area-weighted normal of the geometry
     *    that actually uses it (a vertex normal that disagrees with its own triangles is what
     *    produces bands of light and dark on a smooth slope),
     *  - across every mesh edge: the dihedral of the two faces against the difference of the two
     *    endpoint normals. Nearly flat geometry with a large normal step is the signature of a
     *    banded / quantised normal field, which is what a stripe pattern on screen is made of,
     *  - how many normals are exactly lattice aligned (components 0, 1 or 1/sqrt(3) to 1e-3),
     *    the fingerprint of a finite difference of clamped int8 densities.
     */
    void RunNormalCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const;

    /** Structural duplicate test: resident chunks sharing volume with finer resident chunks. */
    int32 RunVolumeOverlapCheck() const;

    /**
     * Debug: print what the transition layer of one chunk face sees for a window of its 64x64
     * transition cells - the nine full-resolution plane weights, the 9-bit case, the table class,
     * the table's edge list and the interpolated world position of every crossing. A crack reported
     * by RunWatertightCheck can be replayed from this output in Tools/tv_lod3.py.
     */
    void DumpTransitionPatch(const FChunkKey& Key, int32 Face,
        int32 Cu0, int32 Cu1, int32 Cv0, int32 Cv1) const;

    /** Debug: same for a window of a chunk's regular cells (weights, case, class, crossings). */
    void DumpChunkCells(const FChunkKey& Key, int32 X0, int32 X1, int32 Y0, int32 Y1,
        int32 Z0, int32 Z1) const;

    /** One queued patch dump, run by StreamTick right after the last scheduled SelfTest run. */
    struct FDumpRequest
    {
        FChunkKey Key;
        bool bCells = false;
        int32 Face = 1;
        int32 U0 = 0, U1 = 0, V0 = 0, V1 = 0;
        int32 X0 = 0, X1 = 0, Y0 = 0, Y1 = 0, Z0 = 0, Z1 = 0;
    };

    /** Debug: queue a patch dump to run together with the scheduled SelfTest. */
    void QueueDumpAfterSelfTest(const FDumpRequest& Request);

    /** Debug: queue a shading-quality pass to run once streaming has settled. */
    void QueueNormalCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports);

    bool bPendingNormalCheck = false;
    int32 PendingNormalCheckLod = 2;
    int32 PendingNormalCheckDetail = 8;

    /**
     * The same measurement as RunNormalCheck, taken across chunk boundaries instead of inside one
     * mesh: a census of every stored position that occurs in more than one place, and of every
     * triangle edge that occurs in two meshes, split by who owns the two sides (this chunk's own
     * regular cells against this chunk's transition slab, two chunks of the same LOD, a slab and
     * the finer chunk across the interface plane).
     *
     * RunNormalCheck cannot see any of it because its edge map is rebuilt per chunk, which is why
     * a band can score "all stored normals agree with their geometry" there and still show a hard
     * line on screen.
     */
    void RunSeamCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 8) const;

    /** Debug: queue the cross-chunk seam pass to run once streaming has settled. */
    void QueueSeamCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports);

    bool bPendingSeamCheck = false;
    int32 PendingSeamCheckLod = 2;
    int32 PendingSeamCheckDetail = 8;

    /**
     * Vertex identity tolerance for the watertight check, in quantisation steps per LOD0 voxel.
     *
     * 64 is the shipped tolerance and 1024 the strict probe; -1 asks for the strictest the check can
     * express, which RunWatertightCheck derives from the region it is measuring - as many steps per voxel as
     * the 32-bit edge keys carry - and logs beside the float32 spacing it is claiming to separate.
     */
    int32 SelfTestQuantumPerVoxel = 1024;

    /** Debug: schedule the watertight self-test to run from StreamTick after a delay. */
    UFUNCTION(BlueprintCallable, Category = "Voxel|Debug")
    void ScheduleSelfTest(float DelaySeconds, int32 Runs, int32 MaxLodToCheck, int32 DetailReports = 0);

    /**
     * Debug: queue a move of the view target (the pawn or spectator the streaming anchor follows)
     * for StreamTick to apply at DueTime.
     *
     * Every interesting streaming decision happens as the anchor crosses a chunk boundary - which
     * coarse chunk is still needed, which finer chunk replaces it, when the slack that kept it alive
     * stops mattering. A run started from a command line has no way to move a camera, so this is how
     * the travelling case gets measured. See VoxelTerrain.AutoMoveView.
     */
    void AddPendingViewMove(double DueTime, const FVector& Offset, bool bSweep = true, bool bKeepInAir = true);

    /**
     * Debug: measure what one edit really costs. Carves and fills a sphere brush next to the view target
     * and reports where the time went - the filter plus re-mesh sweep versus re-deriving the normals of
     * the touched meshes. See VoxelTerrain.BenchEdit.
     */
    void RunBenchEdit(float RadiusWorldUnits, int32 Iterations);

    /** Debug: queue RunBenchEdit() for StreamTick to run at DueTime, so the measurement is taken on a
     *  world that has actually streamed in instead of at startup, when nothing is resident yet. */
    void ScheduleBenchEdit(double DueTime, float RadiusWorldUnits, int32 Iterations);

    /** Queue a spread editing benchmark: one edit pair per streaming tick, centred on Centre. */
    void ScheduleBenchEditSpread(double DueTime, float RadiusWorldUnits, int32 Pairs, const FVector& Centre);

    /**
     * Debug: end the session at DueTime.
     *
     * A command line run cannot wait for what it scheduled: -ExecCmds fires once at startup, the tests
     * it queues run a minute and a half later, and the process then ticks forever, which is what makes
     * a headless regression run impossible to script. AutoQuit gives the same command line a finish
     * line; see VoxelTerrain.AutoQuit.
     */
    void ScheduleQuit(double DueTime);

    /**
     * Debug: re-mesh every resident chunk at DueTime (VoxelTerrain.AutoRebuildChunks).
     *
     * Same reason as ScheduleStreamRadius: a scripted A/B of mesher settings needs the whole resident set
     * re-meshed once, after the view has settled, so the StreamDiag cost lines measure the same chunk set
     * twice instead of two different streaming histories.
     */
    void ScheduleResidentRebuild(double DueTime, int32 NormalSource = -1, int32 WeldMethod = -1);

    /**
     * Switch the streaming window at a due time (VoxelTerrain.AutoStreamRadius). The point is an A/B in one
     * process: two window configurations measured in the same session, in the same window and focus state,
     * which is the only comparison this project can trust - an unfocused window is throttled, and a second
     * -game process is not the same machine state.
     */
    void ScheduleStreamRadius(double DueTime, int32 XY, int32 Z, int32 Shell, int32 MaxLod = -1);

    /**
     * Switch the coverage-alignment rule the LOD windows are rounded with, now or at a due time
     * (VoxelTerrain.AlignPolicy). Same reason as ScheduleStreamRadius: the two rules are only comparable
     * inside one session, and the switch costs nothing but the window bounds, so both halves run on the
     * same world, the same camera path and the same focus state.
     */
    void ScheduleCoverageAlign(double DueTime, int32 Mode);

    /**
     * Debug: log what each alignment policy would ask for with the current radii, shell, MaxLOD and camera
     * - the window bounds and the chunk slots per LOD under mode 0 and mode 1 - before either is measured
     * (VoxelTerrain.AlignPolicy with no argument).
     */
    void LogCoverageAlignment() const;

    /**
     * What is actually at a world position: is the chunk resident, what does its voxel cache say, and how far
     * the column's terrain surface is from that position (VoxelTerrain.ProbeAt).
     *
     * A mesh only exists at solid/air boundaries, so "the screen is empty" has two very different meanings -
     * the camera sitting in open air with nothing streamed around it, or the camera sitting inside solid rock,
     * where every surface around it faces the wrong way and is back-face culled. This is what tells them apart.
     */
    FString DescribeVoxelAt(const FVector& WorldPos) const;
    void ProbeVoxelAt(const FVector& WorldPos);

    /** True when the LOD0 voxel cache says that position is inside ground (false when that chunk is not resident). */
    bool IsPositionInsideSolid(const FVector& WorldPos) const;

    /** Debug: when true, StreamTick runs the watertight self-test on a timer. */
    UPROPERTY(EditAnywhere, Category = "Voxel|Debug")
    bool bAutoSelfTest = false;

    UPROPERTY(EditAnywhere, Category = "Voxel|Debug", meta = (ClampMin = "1"))
    float AutoSelfTestDelay = 15.f;

    UPROPERTY(EditAnywhere, Category = "Voxel|Debug", meta = (ClampMin = "1"))
    int32 AutoSelfTestRuns = 3;

    // ==================== Data ====================

    /** Meshed chunks currently resident, keyed by chunk key. Game thread only. */
    TMap<FChunkKey, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>> ChunkMeshes;

    /** CPU-side voxel (density/weight) cache, kept only so ApplyEdit() can read and rewrite it. */
    TMap<FChunkKey, TSharedPtr<FVoxelChunkData>> ChunkVoxelData;   // voxel (density) cache

    /** Last time (FPlatformTime::Seconds) a chunk was loaded or edited; drives UnloadDelay. */
    TMap<FChunkKey, double> ChunkLastActiveTime;

    //TMap<FChunkKey, FVoxelModificationMap> ChunkModifications;

    /** Per-chunk version counter, bumped on every edit so stale async results are discarded. */
    TMap<FChunkKey, int32> ChunkVersions;

    /** Chunks with an async task in flight; prevents duplicate requests in StreamTick(). */
    TSet<FChunkKey> RequestedChunks;

    /**
     * Resident chunks whose replacement mesh is in flight (see RemeshResidentChunkInPlace). The old mesh
     * stays in ChunkMeshes and keeps being drawn, so a re-mesh cannot open a hole; the set exists so the
     * mask scan does not re-dispatch the same chunk on every tick, and so a coarser chunk that would
     * sample this one as a finer source defers instead of building against data that is about to change.
     */
    TSet<FChunkKey> RemeshingChunks;

    /** Coverage-gap census: when a chunk last stopped having geometry, or when it was first demanded.
      * Read at install time by NoteChunkGeometryArrived; pruned by the unload rules and the streaming scan. */
    TMap<FChunkKey, double> ChunkGeometryAbsentSince;

    /** Of those, the ones that stopped having geometry because a re-mesh tore them down (rather than
      * never having existed) - reported apart, because that gap is the part the streaming controls. */
    TSet<FChunkKey> ChunkGeometryTornDown;


    /** Debug bookkeeping for bAutoSelfTest / ScheduleSelfTest(). */
    double SelfTestDueTime = 0.0;
    int32 AutoSelfTestRunsLeft = 0;
    int32 SelfTestMaxLOD = VoxelLOD::MaxLOD;
    int32 SelfTestDetail = 0;

    /** Bench edit queued by VoxelTerrain.BenchEdit with a delay; negative due time means none queued. */
    double BenchEditDueTime = -1.0;
    float BenchEditRadius = 300.f;
    int32 BenchEditIterations = 0;

    /**
     * Spread bench edit queued by VoxelTerrain.BenchEdit ... <spread>: one edit pair per streaming tick
     * (~6 Hz, i.e. how fast a held mouse button edits) instead of one synchronous burst, so the frame
     * rate while the player is editing can be measured instead of argued about.
     */
    double BenchSpreadDueTime = -1.0;
    double BenchSpreadStartSeconds = 0.0;
    float BenchSpreadRadius = 300.f;
    int32 BenchSpreadLeft = 0;
    int32 BenchSpreadIndex = 0;
    FVector BenchSpreadCentre = FVector::ZeroVector;

    /** Exit queued by VoxelTerrain.AutoQuit; negative due time means none queued. */
    double QuitDueTime = -1.0;

    /** Re-mesh queued by VoxelTerrain.AutoRebuildChunks, kept in due-time order. */
    struct FQueuedChunkRebuild
    {
        double DueTime = 0.0;
        /** Mesher settings to switch to first; -1 leaves that setting alone. */
        int32 NormalSource = -1;
        int32 WeldMethod = -1;
    };
    TArray<FQueuedChunkRebuild> QueuedRebuilds;

    /**
     * Re-request every resident chunk mesh, and keep trying while some of them were in flight.
     * See RebuildResidentChunks; these are its retry budget.
     */
    static constexpr int32 RebuildRetriesMax = 5;
    bool bRebuildRetrying = false;
    int32 RebuildRetriesLeft = 0;
    double RebuildRetryDueTime = -1.0;

    // Pending VoxelTerrain.AutoStreamRadius switch, applied by the streaming tick.
    double StreamRadiusDueTime = -1.0;
    int32 PendingRadiusXY = -1;
    int32 PendingRadiusZ = -1;
    int32 PendingShell = -1;
    int32 PendingMaxLod = -1;

    /** Pending VoxelTerrain.AlignPolicy switch, applied by the streaming tick; negative due time means none. */
    double AlignPolicyDueTime = -1.0;
    int32 PendingAlignMode = -1;

    /** Windows the streaming pass last built; diagnostics use them to ask the same questions. */
    TArray<VoxelLOD::FLODWindow> CachedWindows;

    /**
     * Streaming memory governor state. Cut level 0 = stream exactly what the properties ask for;
     * 1..StreamingMaxLOD = that many outermost LOD shells dropped; beyond that = every window radius
     * shortened by (cut level - StreamingMaxLOD) chunks. Reset whenever the guard is switched off.
     */
    int32 GuardCutLevel = 0;
    /** LOD and LOD0 radius the last tick actually streamed at, for the diagnostic line. */
    int32 GuardActiveMaxLOD = 0;
    int32 GuardRadiusCut = 0;
    /** Last time the guard cut a step and the last time it relaxed one step (the two hystereses). */
    double GuardLastCutTime = 0.0;
    double GuardLastRelaxTime = 0.0;
    /** So a guard that stays engaged for a minute logs once, not every 0.16 s. */
    bool bGuardEngagedLogged = false;

    /** Transition mask each resident chunk was meshed with; a change forces a re-mesh. */
    TMap<FChunkKey, uint8> ChunkTransitionMasks;

    /**
     * How many worker tasks are inside UVoxelGenerator::GenerateChunk (see SpawnChunkAsyncTask) or the
     * vegetation cook (see DispatchVegetationTask) right now. Those calls read the generator UObject, this
     * component's own containers and the process-wide noise arrays, and none of them survives the end of a
     * PIE session: UWorld::CleanupWorld with bSessionEnded=true is followed by a garbage collection, which
     * can free the generator and this component while a worker is still inside the call it started a moment
     * earlier (Async has no handle the owner can wait on). A shared pointer, so the counter outlives the
     * component if a worker is the last holder, and EndPlay waits for it to reach zero.
     */
    TSharedPtr<std::atomic<int32>> WorkerTasksInFlight;

    /**
     * Subscription to FWorldDelegates::OnWorldBeginTearDown (UWorld::BeginTearingDown, World.cpp), which is
     * the earliest teardown signal this component gets - it runs before UWorld::CleanupWorld and long before
     * the garbage collection that can free the generator. It is what actually drains the workers when a PIE
     * session is stopped; EndPlay is the second, later barrier.
     */
    FDelegateHandle TearDownBarrierHandle;

    /** Block this (game) thread until WorkerTasksInFlight reaches zero, then return. */
    void WaitForWorkerTasks(int32 TimeoutMs = 15000);

    /**
     * Game thread: forget one dispatch record whose task gave up before producing a result.
     *
     * A record that is never cleared is worse than a lost chunk: BuildChunkMeshJob will not dispatch that
     * chunk again (it looks requested), and it keeps occupying a slot of MaxConcurrentChunkRequests, which
     * throttles every other window for the rest of the session.
     */
    void ForgetRequestedChunk(const FChunkKey& Key);

    /** Patch dumps queued by VoxelTerrain.AutoDumpPatch / VoxelTerrain.AutoDumpCells. */
    TArray<FDumpRequest> PendingDumps;

    /** One queued move of the view target, applied by StreamTick once DueTime has passed. */
    struct FPendingViewMove
    {
        double DueTime = 0.0;
        FVector Offset = FVector::ZeroVector;

        /**
         * Sweep = a real move, which is what a player does, and which is therefore blocked: walking down
         * out of the sky stops at the surface and a "descend through the ground" run silently measures a
         * camera that never moved. Sweep 0 teleports instead, so a downward traverse can actually be measured.
         */
        bool bSweep = true;

        /**
         * Stop the sequence before the view target ends up inside solid rock. A chunk mesh only exists at the
         * solid/air boundary, so a camera buried in ground sees surfaces that all face away from it: the screen
         * reads as "no terrain", while the renderer still submits every chunk around it. Teleport runs that are
         * meant to measure the look of a travelling camera therefore stop at the surface.
         */
        bool bKeepInAir = true;
    };

    /** View moves queued by VoxelTerrain.AutoMoveView. */
    TArray<FPendingViewMove> PendingViewMoves;

    //TArray<FChunkKey> PendingPushToSceneProxy;

    /** Union of the bounds of all resident chunks, returned by CalcBounds(). */
    FBox LocalBounds = FBox(ForceInit);

    //bool bBoundsDirty = false;

    /** Handle of the ~0.16s core ticker that drives StreamTick(). */
    FTSTicker::FDelegateHandle TickHandle;

    /** Handle of the ~0.33s core ticker that drives ProcessCollisionQueue(). */
    FTSTicker::FDelegateHandle CollisionTickHandle;

    /** Handle of the per-frame core ticker that drains DirtyCollisionChunks (see ProcessDirtyCollisionRebuilds). */
    FTSTicker::FDelegateHandle CollisionDirtyTickHandle;

    // ==================== Collision system ====================
public:
    /** Pre-allocates PoolSize hidden ProceduralMeshComponents and registers them (collision disabled until acquired). */
    void PrewarmCollisionPool(int32 PoolSize);

    /** Pops a component from the pool and enables QueryAndPhysics. Returns nullptr when the pool is exhausted. */
    UProceduralMeshComponent* AcquireCollisionComponent();

    /** Clears all mesh sections, disables collision and pushes the component back into the pool. */
    void ReturnCollisionComponent(UProceduralMeshComponent* PMC);

private:
    /**
     * Collision heartbeat, driven by a ~0.33s core ticker.
     *
     * Releases proxies that fell outside CollisionRadius, then creates proxies for every
     * resident chunk inside the radius. Editing does not re-cook here either: ApplyEdit() marks the
     * chunks it touched dirty and ProcessDirtyCollisionRebuilds() re-cooks them a few per frame,
     * which is why an edited chunk is collidable a frame or two after the click rather than inside it.
     */
    void ProcessCollisionQueue();

    /** Releases the collision proxy of one chunk back into the pool, if any. */
    void RemoveCollisionForChunk(const FChunkKey& Key);

    /**
     * Write a chunk mesh into a collision component's section 0 (the one place the CPU mesh becomes
     * physics). Shared by the natural streaming path and the edit path so the two cannot drift apart.
     * An empty mesh clears the section instead of leaving the previous one behind.
     */
    void CookCollisionSection(UProceduralMeshComponent* PMC, const FVoxelMeshData& Mesh);

    /** Remember that a chunk's collision section no longer matches its mesh. Called from ApplyEdit(). */
    void MarkCollisionDirty(const FChunkKey& Key);

    /**
     * Re-cook up to CollisionRebuildsPerTick of the chunks ApplyEdit() marked dirty, nearest the pawn
     * first, and stop early if the work passes ~2 ms. Runs from a per-frame core ticker, so an edit
     * burst is spread over a few frames instead of stacking every physics cook into the click frame.
     */
    void ProcessDirtyCollisionRebuilds();

    /** Chunks whose collision section is stale because an edit changed their mesh. */
    TSet<FChunkKey> DirtyCollisionChunks;

    /** Scratch buffers for CookCollisionSection (game thread only, kept between calls). */
    TArray<FVector> CollisionScratchVerts;
    TArray<int32> CollisionScratchTris;

    /** Destroys every active collision proxy and every pooled component. Called from EndPlay(). */
    void ClearAllCollisions();

    /** Free list of ProceduralMeshComponents. */
    UPROPERTY()
    TArray<TObjectPtr<UProceduralMeshComponent>> CollisionComponentPool;

    /** Chunks that currently own a collision component. */
    TMap<FChunkKey, TObjectPtr<UProceduralMeshComponent>> ChunkCollisionProxies;

public:
    /**
     * Reads every NoiseLayers / NoiseLayers3D texture into float arrays and publishes them
     * to the generator's global layer arrays.
     *
     * Two code paths: editor builds read FImage from the source texture, packaged builds
     * read the cooked platform mip data (PF_G8 / PF_B8G8R8A8 / PF_R8G8B8A8 only).
     * sRGB textures are linearised so both paths produce identical values.
     * Gated by the VOXEL_USE_NOISE_TEXTURE define.
     */
    void LoadNoiseTextureData();

    /** 2D noise layers, sampled once at BeginPlay. */
    UPROPERTY(EditAnywhere, Category = "Voxel|Noise")
    TArray<FVoxelNoiseLayerInfo> NoiseLayers;

    /** 3D volume noise layers, sampled once at BeginPlay. */
    UPROPERTY(EditAnywhere, Category = "Voxel|Noise3D")
    TArray<FVoxelNoiseLayer3DInfo> NoiseLayers3D;


private: // vegetation system

    /**
     * Reads BiomeTexture into CachedBiomeData as normalised R-channel floats.
     * Packaged path only: relies on the cooked platform mip data, so the texture must be
     * CPU-readable (no compression that hides the R channel). Square textures only.
     */
    void InitBiomeTexture();

    /**
     * Dispatches the per-chunk vegetation scatter to the thread pool.
     *
     * No-op when BiomeTexture, CachedBiomeData or VegetationConfigs is empty. The pure
     * calculation runs on the pool (CalculateVegetationForChunk) and the instances are
     * handed back to the game thread. NOTE: the game-thread side that pushes the instances
     * into HISM is currently empty, so nothing is spawned yet.
     */
    void DispatchVegetationTask(FChunkKey Key, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh);

    /**
     * Pure, side-effect-free scatter computation for one chunk.
     *
     * Steps: filter vertices by normal (upward facing only) -> bilinearly sample the biome
     * texture at the vertex XY -> decode a biome ID -> for every matching config run a
     * deterministic hash test against Density -> sort candidates by PlaceRadius -> reject
     * overlaps through a 200-unit spatial hash grid -> assign a random scale / yaw.
     *
     * @param Mesh        Chunk mesh to scatter over.
     * @param Key         Chunk key, used to seed the deterministic random generator.
     * @param LocalData   Flattened biome texture (R channel, 0..1).
     * @param LocalSize   Edge length of the biome texture.
     * @param WorldSize   World size the biome texture is stretched over.
     * @param Configs     Vegetation rules to evaluate.
     * @return Accepted instances (Location in world space, PlantId = config index).
     */
    TArray<FVegetationInstanceData> CalculateVegetationForChunk(
        const FVoxelMeshData& Mesh,
        const FChunkKey& Key,
        const TArray<float>& LocalData,
        int32 LocalSize,
        float WorldSize,
        const TArray<FVoxelVegetationConfig>& Configs) const;
public:
    /** Biome map: the R channel encodes the biome ID that selects which vegetation config applies. */
    UPROPERTY(EditAnywhere, Category = "Voxel|Vegetation")
    TObjectPtr<UTexture2D> BiomeTexture = nullptr;
private:
    /** CPU copy of BiomeTexture, filled by InitBiomeTexture(). */
    TArray<float> CachedBiomeData;
public:
    /** Vegetation rules; an empty array disables the whole vegetation system. */
    UPROPERTY(EditAnywhere, Category = "Voxel|Vegetation")
    TArray<FVoxelVegetationConfig> VegetationConfigs;
private:
    // HISM object pool
    /** Free list of instanced-mesh components, prewarmed in BeginPlay(). */
    UPROPERTY()
    TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> HISMPool;

    // HISM components currently borrowed by each chunk, so they can be returned on unload
    /** HISMs currently borrowed by each chunk, so they can be returned on unload. */
    TMap<FChunkKey, TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>>> ChunkActiveHISMs;

    // Core pool methods
    /** Pre-allocates PoolSize hidden, collision-less HISMs. */
    void PrewarmHISMPool(int32 PoolSize);

    /**
     * Pops a HISM from the pool, clears it, assigns Mesh and makes it visible.
     * Falls back to creating a new component when the pool is empty, so it never fails.
     */
    UHierarchicalInstancedStaticMeshComponent* AcquireHISM(UStaticMesh* Mesh);

    /** Clears instances, hides the component and pushes it back into the pool. */
    void ReturnHISM(UHierarchicalInstancedStaticMeshComponent* HISM);

private:
    /** Generator instance, created from VoxelGeneratorClass in BeginPlay(). */
    UPROPERTY()
    TObjectPtr<UVoxelGenerator> VoxelGenerator = nullptr;

    /** Class used to spawn VoxelGenerator. Set this in the editor to swap generation strategies. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel", meta = (AllowPrivateAccess = "true"))
    TSubclassOf<UVoxelGenerator> VoxelGeneratorClass;
};
// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VoxelTerrainComponent.h"
#include "VoxelTerrain.h"
#include "VoxelSceneProxy.h"
#include "VoxelGenerator.h"
#include "VoxelChunkData.h"
#include "TransvoxelMesher.h"
#include "Transvoxel.h"      // lookup tables, used by the debug patch dumps below
#include "VoxelVertexKey.h"  // FVertexPosKey / FEdgePosKey: shared with FTransvoxelMesher's weld pass
#include "RenderingThread.h"
#include "ProceduralMeshComponent.h"
#include "Materials/Material.h"
#include "MaterialDomain.h"
#include "Async/Async.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "UObject/UObjectIterator.h"

#include "GameFramework/Pawn.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"                      // FApp::HasFocus(), see the focus accounting in StreamTick
#include "Engine/Engine.h"                 // GEngine->Exec(TEXT("Quit")) for VoxelTerrain.AutoQuit
#include "Engine/Texture2D.h"
#include "ImageUtils.h"
#include "TextureResource.h"              // FTexture2DMipMap
#include "Engine/World.h"                 // UWorld (see also GameFramework/* above)


UVoxelTerrainComponent::UVoxelTerrainComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
    bUseAsOccluder = false;
    CastShadow = true;

    // Default generator so a freshly added component produces terrain without any setup.
    // Replace it in the Details panel (VoxelGeneratorClass) to use your own generator.
    VoxelGeneratorClass = UVoxelGenerator::StaticClass();

    // Counts the worker tasks that are inside GenerateChunk or the vegetation cook. EndPlay waits for
    // this to reach zero (see WaitForWorkerTasks and UVoxelTerrainComponent::WorkerTasksInFlight).
    WorkerTasksInFlight = MakeShared<std::atomic<int32>>(0);
}

// ============================================================
// BeginPlay / EndPlay
// ============================================================
void UVoxelTerrainComponent::BeginPlay()
{
    Super::BeginPlay();
    if (!VoxelGenerator && VoxelGeneratorClass)
    {
        VoxelGenerator = NewObject<UVoxelGenerator>(this, VoxelGeneratorClass);
    }
    if (TerrainMaterial)
    {
        TerrainMaterial->EnsureIsComplete();
    }
    InitBiomeTexture(); // 初始化生物群系的noise贴图
    LoadNoiseTextureData();
    PrewarmCollisionPool(256);  //初始化碰撞对象池
    PrewarmHISMPool(256);   //初始化植被对象池

    ChunkMeshes.Reserve(1024);
    ChunkVoxelData.Reserve(1024);
    ChunkLastActiveTime.Reserve(1024);
    //ChunkModifications.Reserve(1024);
    ChunkVersions.Reserve(1024);
    RequestedChunks.Reserve(1024);
    //PendingPushToSceneProxy.Reserve(64);
    ChunkCollisionProxies.Reserve(64);

    // StreamTick：自然加载/卸载（异步）
    SelfTestDueTime = FPlatformTime::Seconds() + (double)AutoSelfTestDelay;
    AutoSelfTestRunsLeft = AutoSelfTestRuns;

    TickHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateWeakLambda(this, [this](float)
            {
                StreamTick();
                return true;
            }), 0.16f);

    // Earliest teardown barrier. UWorld::BeginTearingDown is the first thing a stopping PIE session does
    // (the log line "BeginTearingDown for /Game/Map/UEDPIE_0_...") and it happens before CleanupWorld and
    // before the garbage collection that frees the generator this component's workers are calling into.
    // A component can begin play more than once (level streaming, an Activate/Deactivate cycle), so the
    // previous subscription is dropped first: EndPlay can only remove one handle, and a leftover one would
    // keep firing on a component that is on its way out.
    if (TearDownBarrierHandle.IsValid())
    {
        FWorldDelegates::OnWorldBeginTearDown.Remove(TearDownBarrierHandle);
        TearDownBarrierHandle.Reset();
    }

    TearDownBarrierHandle = FWorldDelegates::OnWorldBeginTearDown.AddWeakLambda(this,
        [this](UWorld* TearDownWorld)
        {
            if (TearDownWorld == GetWorld())
            {
                // Logged unconditionally, including the usual 0 in flight: when a stop does crash, this line is
                // the difference between "the barrier held" and "the barrier never ran".
                const int32 InFlightAtStart = WorkerTasksInFlight.IsValid()
                    ? WorkerTasksInFlight->load(std::memory_order_acquire) : 0;
                const double StartWall = FPlatformTime::Seconds();
                WaitForWorkerTasks();
                const double Waited = FPlatformTime::Seconds() - StartWall;

                UE_LOG(LogVoxelTerrain, Display,
                    TEXT("StreamDiag teardown: %d chunk worker task(s) were in flight when %s began tearing down; "
                         "waited %.2f s for them (%d resident chunks left)"),
                    InFlightAtStart, *TearDownWorld->GetName(), Waited, ChunkMeshes.Num());
            }
        });

    // CollisionTick：自然场景的碰撞回收 + 创建
    // 编辑触发的碰撞重 cook 走下面的 DirtyCollisionTick，不在 ApplyEdit 里同步做
    CollisionTickHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateWeakLambda(this, [this](float)
            {
                ProcessCollisionQueue();
                return true;
            }), 0.33f);

    // DirtyCollisionTick：每帧一拍，把上一次编辑标脏的 chunk 碰撞重 cook 几块
    // （CollisionRebuildsPerTick）。没有脏块时它直接返回，不花任何钱。
    DirtyCollisionChunks.Reserve(64);
    CollisionDirtyTickHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateWeakLambda(this, [this](float)
            {
                ProcessDirtyCollisionRebuilds();
                return true;
            }), 0.0f);

}

void UVoxelTerrainComponent::EndPlay(const EEndPlayReason::Type Reason)
{
    if (TickHandle.IsValid())
        FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
    TickHandle.Reset();

    if (CollisionTickHandle.IsValid())
        FTSTicker::GetCoreTicker().RemoveTicker(CollisionTickHandle);
    CollisionTickHandle.Reset();

    if (CollisionDirtyTickHandle.IsValid())
        FTSTicker::GetCoreTicker().RemoveTicker(CollisionDirtyTickHandle);
    CollisionDirtyTickHandle.Reset();

    if (TearDownBarrierHandle.IsValid())
    {
        FWorldDelegates::OnWorldBeginTearDown.Remove(TearDownBarrierHandle);
        TearDownBarrierHandle.Reset();
    }

    // The tickers are gone, so nothing new is dispatched from here on. What is already in the worker pool
    // still has to finish: it is inside GenerateChunk on the generator UObject, and the end of a PIE session
    // garbage-collects that generator (and this component) a moment after this function returns.
    WaitForWorkerTasks();

    ClearAllCollisions();

    Super::EndPlay(Reason);
}

// ============================================================
// Teardown barrier for worker tasks (see WorkerTasksInFlight)
// ============================================================
void UVoxelTerrainComponent::WaitForWorkerTasks(int32 TimeoutMs)
{
    if (!WorkerTasksInFlight.IsValid()) return;

    const double StartWall = FPlatformTime::Seconds();
    const double TimeoutSec = (double)FMath::Max(0, TimeoutMs) / 1000.0;

    while (true)
    {
        const int32 Remaining = WorkerTasksInFlight->load(std::memory_order_acquire);
        if (Remaining <= 0) return;

        const double Elapsed = FPlatformTime::Seconds() - StartWall;
        if (Elapsed > TimeoutSec)
        {
            // Never hang the editor: report it loudly instead, so a worker that is stuck for some other
            // reason shows up here rather than as an unexplained stall on Stop.
            UE_LOG(LogVoxelTerrain, Error,
                TEXT("WaitForWorkerTasks: %d worker task(s) still running after %.1f s - teardown continues anyway"),
                Remaining, Elapsed);
            return;
        }
        FPlatformProcess::Sleep(0.001f);
    }
}

void UVoxelTerrainComponent::ForgetRequestedChunk(const FChunkKey& Key)
{
    if (!RequestedChunks.Remove(Key)) return;

    RemeshingChunks.Remove(Key);
    ChunkGeometryAbsentSince.Remove(Key);
    ChunkGeometryTornDown.Remove(Key);

    UE_LOG(LogVoxelTerrain, Verbose,
        TEXT("ForgetRequestedChunk: chunk (%d, %d, %d) LOD %d - its generation task gave up before producing a result"),
        Key.X, Key.Y, Key.Z, Key.LOD);
}

// ============================================================
// 噪声贴图加载
// ============================================================


void UVoxelTerrainComponent::LoadNoiseTextureData()
{
#if VOXEL_USE_NOISE_TEXTURE
    // sRGB 逆变换（仅当纹理被标记为 sRGB 时才应用，保证两条路径结果一致）
    auto SRGBToLinear = [](float C)
        {
            return (C <= 0.04045f) ? (C / 12.92f) : FMath::Pow((C + 0.055f) / 1.055f, 2.4f);
        };

    // ==================== 2D 噪声层 ====================
    TSharedPtr<TArray<UVoxelGenerator::FNoiseLayerData>> NewLayers2D = MakeShared<TArray<UVoxelGenerator::FNoiseLayerData>>();
    NewLayers2D->Reserve(NoiseLayers.Num());

    for (const FVoxelNoiseLayerInfo& LayerInfo : NoiseLayers)
    {
        if (!LayerInfo.Texture) continue;

        TArray<float> F;
        int32 SX = 0;
        int32 SY = 0;

#if WITH_EDITORONLY_DATA
        // ---------------- 编辑器路径：保持原有逻辑 ----------------
        FImage SourceImage;
        if (!LayerInfo.Texture->Source.GetMipImage(SourceImage, 0)) continue;

        SX = SourceImage.SizeX;
        SY = SourceImage.SizeY;
        if (SX != SY || SX < 4) continue;

        const int32 NumPixels = SX * SY;
        F.SetNumUninitialized(NumPixels);
        const uint8* P = (const uint8*)SourceImage.RawData.GetData();

        bool bAlreadyLinear = false;
        if (SourceImage.Format == ERawImageFormat::G8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i] / 255.f;
        }
        else if (SourceImage.Format == ERawImageFormat::BGRA8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i * 4 + 2] / 255.f;
        }
        else
        {
            FImage RGBAImage;
            SourceImage.CopyTo(RGBAImage, ERawImageFormat::BGRA8, EGammaSpace::Linear);
            const uint8* RGBA_P = (const uint8*)RGBAImage.RawData.GetData();
            for (int32 i = 0; i < NumPixels; ++i) F[i] = RGBA_P[i * 4 + 2] / 255.f;
            bAlreadyLinear = true; // CopyTo 已做线性化，避免重复转换
        }

        if (!bAlreadyLinear && LayerInfo.Texture->SRGB)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = SRGBToLinear(F[i]);
        }
#else
        // ---------------- 打包路径：通过 PlatformData 读取 ----------------
        FTexturePlatformData* PlatformData = LayerInfo.Texture->GetPlatformData();
        if (!PlatformData || PlatformData->Mips.Num() == 0) continue;

        FTexture2DMipMap& Mip = PlatformData->Mips[0];
        SX = Mip.SizeX;
        SY = Mip.SizeY;
        if (SX != SY || SX < 4) continue;

        const EPixelFormat PixelFormat = PlatformData->PixelFormat;
        int32 BytesPerPixel = 0;
        if (PixelFormat == PF_G8)
        {
            BytesPerPixel = 1;
        }
        else if (PixelFormat == PF_B8G8R8A8 || PixelFormat == PF_R8G8B8A8)
        {
            BytesPerPixel = 4;
        }
        else
        {
            UE_LOG(LogVoxelTerrain, Warning,
                TEXT("Noise texture %s has unsupported pixel format for CPU read in packaged build."),
                *LayerInfo.Texture->GetName());
            continue;
        }

        Mip.BulkData.ForceBulkDataResident();

        const int32 NumPixels = SX * SY;
        const int64 ExpectedSize = (int64)NumPixels * BytesPerPixel;
        if (Mip.BulkData.GetBulkDataSize() != ExpectedSize)
        {
            UE_LOG(LogVoxelTerrain, Error,
                TEXT("Noise texture %s BulkData size mismatch: expected %lld, got %lld"),
                *LayerInfo.Texture->GetName(), ExpectedSize, Mip.BulkData.GetBulkDataSize());
            continue;
        }

        F.SetNumUninitialized(NumPixels);

        void* RawData = Mip.BulkData.Lock(LOCK_READ_ONLY);
        if (!RawData) continue;

        const uint8* P = (const uint8*)RawData;
        if (PixelFormat == PF_G8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i] / 255.f;
        }
        else if (PixelFormat == PF_B8G8R8A8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i * 4 + 2] / 255.f;
        }
        else // PF_R8G8B8A8
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i * 4 + 0] / 255.f;
        }

        Mip.BulkData.Unlock();

        if (LayerInfo.Texture->SRGB)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = SRGBToLinear(F[i]);
        }
#endif

        UVoxelGenerator::FNoiseLayerData NewLayer;
        NewLayer.Data = MakeShared<TArray<float>>(MoveTemp(F));
        NewLayer.Size = SX;
        NewLayer.Frequency = LayerInfo.Frequency;
        NewLayer.Amplitude = LayerInfo.Amplitude;
        NewLayer.Offset = LayerInfo.Offset;
        NewLayers2D->Add(NewLayer);
    }

    // Not published here. Both halves of the table are swapped together at the end of this function, through
    // VoxelNoiseTables::Publish: a worker that starts sampling between the two assignments would otherwise see
    // the new 2D set and the previous level's 3D set, and the statics themselves must not be written while
    // readers are walking them (see VoxelGenerator.h).

    // ==================== 3D 噪声层 ====================
    TSharedPtr<TArray<UVoxelGenerator::FNoiseLayer3DData>> NewLayers3D = MakeShared<TArray<UVoxelGenerator::FNoiseLayer3DData>>();
    NewLayers3D->Reserve(NoiseLayers3D.Num());

    for (const FVoxelNoiseLayer3DInfo& LayerInfo : NoiseLayers3D)
    {
        if (!LayerInfo.Texture) continue;

        TArray<float> F;
        int32 SX = 0;
        int32 SY = 0;
        int32 SZ = 0;

#if WITH_EDITORONLY_DATA
        // ---------------- 编辑器路径：保持原有逻辑 ----------------
        FImage SourceImage;
        if (!LayerInfo.Texture->Source.GetMipImage(SourceImage, 0)) continue;

        SX = SourceImage.SizeX;
        SY = SourceImage.SizeY;
        SZ = LayerInfo.Texture->Source.GetVolumeSizeZ();
        if (SX != SY || SX != SZ || SX < 4) continue;

        const int32 NumPixels = SX * SY * SZ;
        F.SetNumUninitialized(NumPixels);
        const uint8* P = (const uint8*)SourceImage.RawData.GetData();

        bool bAlreadyLinear = false;
        if (SourceImage.Format == ERawImageFormat::G8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i] / 255.f;
        }
        else if (SourceImage.Format == ERawImageFormat::BGRA8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i * 4 + 2] / 255.f;
        }
        else
        {
            FImage RGBAImage;
            SourceImage.CopyTo(RGBAImage, ERawImageFormat::BGRA8, EGammaSpace::Linear);
            const uint8* RGBA_P = (const uint8*)RGBAImage.RawData.GetData();
            for (int32 i = 0; i < NumPixels; ++i) F[i] = RGBA_P[i * 4 + 2] / 255.f;
            bAlreadyLinear = true;
        }

        if (!bAlreadyLinear && LayerInfo.Texture->SRGB)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = SRGBToLinear(F[i]);
        }
#else
        // ---------------- 打包路径：通过 PlatformData 读取 ----------------
        FTexturePlatformData* PlatformData = LayerInfo.Texture->GetPlatformData();
        if (!PlatformData || PlatformData->Mips.Num() == 0) continue;

        FTexture2DMipMap& Mip = PlatformData->Mips[0];
        SX = Mip.SizeX;
        SY = Mip.SizeY;
        SZ = Mip.SizeZ;
        if (SX != SY || SX != SZ || SX < 4) continue;

        const EPixelFormat PixelFormat = PlatformData->PixelFormat;
        int32 BytesPerPixel = 0;
        if (PixelFormat == PF_G8)
        {
            BytesPerPixel = 1;
        }
        else if (PixelFormat == PF_B8G8R8A8 || PixelFormat == PF_R8G8B8A8)
        {
            BytesPerPixel = 4;
        }
        else
        {
            UE_LOG(LogVoxelTerrain, Warning,
                TEXT("Noise volume texture %s has unsupported pixel format for CPU read in packaged build."),
                *LayerInfo.Texture->GetName());
            continue;
        }

        Mip.BulkData.ForceBulkDataResident();

        const int32 NumPixels = SX * SY * SZ;
        const int64 ExpectedSize = (int64)NumPixels * BytesPerPixel;
        if (Mip.BulkData.GetBulkDataSize() != ExpectedSize)
        {
            UE_LOG(LogVoxelTerrain, Error,
                TEXT("Noise volume texture %s BulkData size mismatch: expected %lld, got %lld"),
                *LayerInfo.Texture->GetName(), ExpectedSize, Mip.BulkData.GetBulkDataSize());
            continue;
        }

        F.SetNumUninitialized(NumPixels);

        void* RawData = Mip.BulkData.Lock(LOCK_READ_ONLY);
        if (!RawData) continue;

        const uint8* P = (const uint8*)RawData;
        if (PixelFormat == PF_G8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i] / 255.f;
        }
        else if (PixelFormat == PF_B8G8R8A8)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i * 4 + 2] / 255.f;
        }
        else // PF_R8G8B8A8
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = P[i * 4 + 0] / 255.f;
        }

        Mip.BulkData.Unlock();

        if (LayerInfo.Texture->SRGB)
        {
            for (int32 i = 0; i < NumPixels; ++i) F[i] = SRGBToLinear(F[i]);
        }
#endif

        UVoxelGenerator::FNoiseLayer3DData NewLayer;
        NewLayer.Data = MakeShared<TArray<float>>(MoveTemp(F));
        NewLayer.Size = SX;
        NewLayer.Frequency = LayerInfo.Frequency;
        NewLayer.Amplitude = LayerInfo.Amplitude;
        NewLayer.Offset = LayerInfo.Offset;
        NewLayers3D->Add(NewLayer);
    }

    VoxelNoiseTables::Publish(NewLayers2D, NewLayers3D);
#endif
}




// ============================================================
// Proxy / Bounds / Materials
// ============================================================
FPrimitiveSceneProxy* UVoxelTerrainComponent::CreateSceneProxy()
{
    return new FVoxelSceneProxy(this, TerrainMaterial);
}

FBoxSphereBounds UVoxelTerrainComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    if (LocalBounds.IsValid)
        return FBoxSphereBounds(LocalBounds);
    return FBoxSphereBounds(FBox(FVector(-100000.f), FVector(100000.f)));
}

void UVoxelTerrainComponent::GetUsedMaterials(
    TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials) const
{
    if (TerrainMaterial)
        OutMaterials.Add(TerrainMaterial);
    else if (UMaterial* DefaultMat = UMaterial::GetDefaultMaterial(MD_Surface))
        OutMaterials.Add(DefaultMat);
}

// ============================================================
// 坐标转换
// ============================================================
FIntVector UVoxelTerrainComponent::WorldToBaseChunk(const FVector& WorldPos) const
{
    const float BaseChunkSize = VoxelConfig::ChunkSize * VoxelConfig::VoxelSize;
    return FIntVector(
        FMath::FloorToInt(WorldPos.X / BaseChunkSize),
        FMath::FloorToInt(WorldPos.Y / BaseChunkSize),
        FMath::FloorToInt(WorldPos.Z / BaseChunkSize));
}

// ============================================================
// 加载耗时计时（诊断用，不参与任何生成决定）
// ============================================================
// Why this exists: "LOD0 loads slowly" is three different claims - the game thread asking for too
// few chunks per tick, the thread pool not having room for the chunks it asked for, or the worker
// work itself being expensive. They are fixed differently, so the streaming pass now reports which
// one it is. Every stage is timed with FPlatformTime::Seconds() (a few tens of nanoseconds against
// a chunk that costs tens of milliseconds), summed per LOD with FPlatformAtomics::InterlockedAdd, and
// printed by the existing 5 s StreamDiag block. Nothing here feeds back into what gets loaded.
namespace VoxelChunkTiming
{
    static constexpr int32 NumLODs = VoxelLOD::MaxLOD + 1;

    struct FCounters
    {
        // Nanoseconds accumulated since the last report, read as running totals (a racy read of one
        // in-flight chunk is noise in a diagnostic, and a lock here would be measured too).
        volatile int64 Chunks[NumLODs]      = {0};
        volatile int64 QueueNs[NumLODs]     = {0};  // request -> worker start: pool saturation
        volatile int64 VoxelNs[NumLODs]     = {0};  // UVoxelGenerator::GenerateChunk
        volatile int64 FaceNs[NumLODs]      = {0};  // BuildFineFace over the transitioned faces
        volatile int64 RegMeshNs[NumLODs]   = {0};  // regular cells
        volatile int64 TransMeshNs[NumLODs] = {0};  // transition slabs
        volatile int64 PostNs[NumLODs]      = {0};  // UVs + bounds
        volatile int64 Tris[NumLODs]        = {0};

        // Game thread costs that compete with the streaming pass in the same ticker.
        volatile int64 StreamLoopNs   = 0;   // candidate scan + request dispatch
        volatile int64 StreamTicks    = 0;
        volatile int64 CollisionNs    = 0;   // ProcessCollisionQueue body
        volatile int64 CollisionCalls = 0;
        volatile int64 AcceptNs       = 0;   // OnChunkGenerated: store + render enqueue
        volatile int64 AcceptCalls    = 0;

        // Churn counters. Resident chunk counts say what the windows hold; these say how much of the
        // streaming work is being thrown away, which is the part a movement hitch is made of.
        volatile int64 UnloadChunks   = 0;   // chunks freed by the unload rules
        volatile int64 UnloadNs       = 0;   // the unload scan itself (game thread)
        volatile int64 WastedChunks   = 0;   // a chunk finished generating and was then dropped: streaming
                                               // had already changed its mind about it
        volatile int64 MaskRequeues   = 0;   // coarse chunks re-meshed because a transition mask changed
        volatile int64 MaskScanNs     = 0;   // the mask scan that decides that (game thread, every tick)
        volatile int64 FootprintNs    = 0;   // EstimateStreamingFootprint (game thread, every tick)
        volatile int64 FootprintCalls = 0;

        // Coverage-gap census (see ChunkGeometryAbsentSince / NoteChunkGeometryArrived): how long a region
        // the streaming pass wants covered had nothing drawn in it. Counted apart because the two causes
        // are different work: a chunk that has never existed is worker + queue latency, a chunk that was
        // torn down to be re-meshed is the teardown itself, and only the second one can be removed.
        volatile int64 CoverageChunks   = 0;   // chunks installed after being demanded with nothing there
        volatile int64 CoverageNs       = 0;
        volatile int64 CoverageMaxNs    = 0;
        volatile int64 RemeshGapChunks  = 0;   // resident chunks that had no geometry mid-re-mesh
        volatile int64 RemeshGapNs      = 0;
        volatile int64 RemeshGapMaxNs   = 0;
        volatile int64 RemeshInPlaceChunks = 0;  // re-meshes dispatched with the old mesh kept on screen
        volatile int64 RemeshLatticeChanged = 0; // of those, the ones whose regenerated lattice differs from the one still meshed above it
        volatile int64 GapOpenChunks    = 0;   // last streaming scan: demanded cells with nothing drawn in them
        volatile int64 GapOpenMaxAgeNs  = 0;   // how long the oldest of them has been like that
        volatile int64 GapOpenCovered   = 0;   // of those, the ones a resident coarser chunk still covers

        // Focus accounting. An unfocused window is throttled by the engine itself - UEditorEngine::Tick
        // disables all viewport rendering when `!FApp::HasFocus()` and the project's "Use Less CPU when in
        // Background" (`EditorSettings`, `bThrottleCPUWhenNotForeground`, on by default) is set, and the game
        // path has `t.IdleWhenNotForeground`. Either one makes a measured frame rate a number about the window
        // manager instead of about the terrain, so the streaming tick samples focus and the fps line says when
        // a report window was unfocused. Sampled per streaming tick (0.16 s).
        volatile int64 FocusTicks         = 0;
        volatile int64 FocusUnfocusedTicks = 0;
    };

    static FCounters Counters;

    // The same idea for the editing path, which is a different bottleneck: one mouse click is one
    // ApplyEdit call that writes voxels, re-meshes every chunk the brush touched, recomputes that
    // chunk's bounds, copies its whole mesh to the render thread and rebuilds its physics section.
    // Without a split like this "editing is slow" cannot be argued with.
    struct FEditCounters
    {
        volatile int64 Calls         = 0;   // ApplyEdit calls that found something to change
        volatile int64 ChunksRemeshed = 0;  // GenerateRegularPartial calls from the edit path
        volatile int64 VoxelWrites   = 0;   // voxels written, halo copies included
        volatile int64 TotalNs       = 0;   // the whole ApplyEdit call
        volatile int64 VoxelNs       = 0;   // brush -> chunk voxel writes
        volatile int64 MeshNs        = 0;   // GenerateRegularPartial per touched chunk
        volatile int64 BoundsNs      = 0;   // bounds over the rebuilt chunk's vertices
        volatile int64 PushNs        = 0;   // deep copy + render command for the chunk
        volatile int64 CollisionNs   = 0;   // PMC section cook, whenever it happens (see CollisionChunks)
        volatile int64 CollisionChunks = 0; // collision sections actually re-cooked for edited chunks
        volatile int64 CoarseNs      = 0;   // invalidating the coarse shells that touch the edit
        volatile int64 CoarseChunks  = 0;   // coarse chunks InvalidateCoarseChunksInBox threw away
        volatile int64 MaskNs        = 0;   // RebuildChunksWithChangedTransitionMask in StreamTick
        volatile int64 MaskChunks    = 0;   // coarse chunks it re-queued
    };

    static FEditCounters EditCounters;

    void ResetEditCounters()
    {
        FPlatformAtomics::InterlockedAdd(&EditCounters.Calls, -EditCounters.Calls);
        FPlatformAtomics::InterlockedAdd(&EditCounters.ChunksRemeshed, -EditCounters.ChunksRemeshed);
        FPlatformAtomics::InterlockedAdd(&EditCounters.VoxelWrites, -EditCounters.VoxelWrites);
        FPlatformAtomics::InterlockedAdd(&EditCounters.TotalNs, -EditCounters.TotalNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.VoxelNs, -EditCounters.VoxelNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.MeshNs, -EditCounters.MeshNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.BoundsNs, -EditCounters.BoundsNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.PushNs, -EditCounters.PushNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.CollisionNs, -EditCounters.CollisionNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.CollisionChunks, -EditCounters.CollisionChunks);
        FPlatformAtomics::InterlockedAdd(&EditCounters.CoarseNs, -EditCounters.CoarseNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.CoarseChunks, -EditCounters.CoarseChunks);
        FPlatformAtomics::InterlockedAdd(&EditCounters.MaskNs, -EditCounters.MaskNs);
        FPlatformAtomics::InterlockedAdd(&EditCounters.MaskChunks, -EditCounters.MaskChunks);
    }

    void ReportEdits()
    {
        // Every counter is copied out of the volatile fields into plain locals first. Printed straight
        // out of the volatile members, UE_LOG's format checking quietly turned all of the millisecond
        // conversions into 0.0 while the raw nanosecond conversions next to them came out correct.
        const int64 Calls         = EditCounters.Calls;
        const int64 Chunks        = EditCounters.ChunksRemeshed;
        const int64 Writes        = EditCounters.VoxelWrites;
        const int64 TotalNs       = EditCounters.TotalNs;
        const int64 VoxelNs       = EditCounters.VoxelNs;
        const int64 MeshNs        = EditCounters.MeshNs;
        const int64 BoundsNs      = EditCounters.BoundsNs;
        const int64 PushNs        = EditCounters.PushNs;
        const int64 CollisionNs   = EditCounters.CollisionNs;
        const int64 CoarseNs      = EditCounters.CoarseNs;
        const int64 CoarseChunks  = EditCounters.CoarseChunks;
        const int64 CollChunks    = EditCounters.CollisionChunks;
        const int64 MaskNs        = EditCounters.MaskNs;
        const int64 MaskChunks    = EditCounters.MaskChunks;

        // Whole numbers of microseconds, printed as integers: no floating point conversion in the log
        // line at all, so nothing can be quietly reformatted away.
        const int64 PerCallUs  = Calls   > 0 ? TotalNs   / (Calls   * 1000) : 0;
        const int64 MeshPerUs  = Chunks  > 0 ? MeshNs    / (Chunks  * 1000) : 0;
        const int64 BoundsPerUs= Chunks  > 0 ? BoundsNs  / (Chunks  * 1000) : 0;
        const int64 PushPerUs  = Chunks  > 0 ? PushNs    / (Chunks  * 1000) : 0;
        const int64 CollPerUs  = Chunks  > 0 ? CollisionNs / (Chunks * 1000) : 0;

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("EditDiag: %d ApplyEdit call(s), %d chunk re-mesh(es), %lld voxel write(s) | %lld us per call"),
            (int32)Calls, (int32)Chunks, (long long)Writes, (long long)PerCallUs);

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("EditDiag split (us total): voxels %lld | remesh %lld | bounds %lld | render copy+push %lld | collision %lld (%d section(s) re-cooked, deferred to the collision ticker) | coarse invalidate %lld (%d chunk(s) thrown away) | transition mask %lld (%d chunk(s) re-queued)"),
            (long long)(VoxelNs / 1000), (long long)(MeshNs / 1000), (long long)(BoundsNs / 1000),
            (long long)(PushNs / 1000), (long long)(CollisionNs / 1000), (int32)CollChunks, (long long)(CoarseNs / 1000),
            (int32)CoarseChunks, (long long)(MaskNs / 1000), (int32)MaskChunks);

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("EditDiag per re-meshed chunk (us): remesh %lld | bounds %lld | render copy+push %lld | collision %lld"),
            (long long)MeshPerUs, (long long)BoundsPerUs, (long long)PushPerUs, (long long)CollPerUs);

        // What the deferral bought: the click frame no longer contains any physics cook.
        const int64 CollCallUs = Calls > 0 ? CollisionNs / (Calls * 1000) : 0;
        UE_LOG(LogVoxelTerrain, Display,
            TEXT("EditDiag click frame: %lld us total per call, of which %lld us is collision cook."),
            (long long)PerCallUs, (long long)CollCallUs);
    }

    FORCEINLINE int64 NowNs() { return (int64)(FPlatformTime::Seconds() * 1e9); }

    struct FScopedAccumulate
    {
        volatile int64& Counter;
        const int64 StartNs;
        explicit FScopedAccumulate(volatile int64& InCounter)
            : Counter(InCounter), StartNs(NowNs()) {}
        ~FScopedAccumulate()
        {
            FPlatformAtomics::InterlockedAdd(&Counter, NowNs() - StartNs);
        }
    };

    FORCEINLINE void Add(volatile int64& Counter, int64 Amount) { FPlatformAtomics::InterlockedAdd(&Counter, Amount); }

    // One line per LOD that produced chunks since the last report, plus the game-thread side.
    // Milliseconds per chunk, so the numbers read as "a LOD0 chunk costs X ms of voxel sampling".
    void Report(int32 ResidentChunks = 0, int32 ChunksWithGeometry = 0, int64 ResidentTriangles = 0)
    {
        // [LOD][field]: field 0 = chunks, 1 = queue, 2 = voxels, 3 = fine faces,
        // 4 = regular mesh, 5 = transition mesh, 6 = uv/bounds, 7 = triangles.
        static int64 Last[NumLODs][8] = {{0}};
        static int64 LastStreamNs = 0, LastStreamTicks = 0;
        static int64 LastCollisionNs = 0, LastCollisionCalls = 0;
        static int64 LastAcceptNs = 0, LastAcceptCalls = 0;
        static int64 LastUnload = 0, LastUnloadNs = 0, LastWaste = 0;
        static int64 LastCoverageChunks = 0, LastCoverageNs = 0;
        static int64 LastRemeshInPlace = 0;
        static int64 LastRemeshLatticeChanged = 0;
        static int64 LastRemeshGapChunks = 0, LastRemeshGapNs = 0;
        static int64 LastMaskChunks = 0, LastMaskNs = 0;
        static int64 LastFootprintNs = 0, LastFootprintCalls = 0;

        constexpr double Ms = 1.0 / 1e6;

        // Chunks completed in this report window across every LOD - the throughput half of the fps line,
        // so a frame-rate dip can be read against the load it is happening during.
        int64 WindowChunks = 0;

        for (int32 L = 0; L < NumLODs; ++L)
        {
            const int64 DChunks = Counters.Chunks[L] - Last[L][0];
            if (DChunks <= 0) continue;
            WindowChunks += DChunks;

            const int64 DQueue = Counters.QueueNs[L] - Last[L][1];
            const int64 DVoxel = Counters.VoxelNs[L] - Last[L][2];
            const int64 DFace = Counters.FaceNs[L] - Last[L][3];
            const int64 DReg = Counters.RegMeshNs[L] - Last[L][4];
            const int64 DTrans = Counters.TransMeshNs[L] - Last[L][5];
            const int64 DPost = Counters.PostNs[L] - Last[L][6];
            const int64 DTris = Counters.Tris[L] - Last[L][7];

            UE_LOG(LogVoxelTerrain, Display,
                TEXT("StreamDiag cost LOD%d: %d chunk(s) | queue %.1f ms | voxels %.1f ms | fine faces %.1f ms | regular mesh %.3f ms | transition mesh %.3f ms | uv/bounds %.3f ms | worker total %.1f ms | %.0f tri/chunk"),
                L, (int32)DChunks,
                (double)DQueue / DChunks * Ms, (double)DVoxel / DChunks * Ms, (double)DFace / DChunks * Ms,
                (double)DReg / DChunks * Ms, (double)DTrans / DChunks * Ms, (double)DPost / DChunks * Ms,
                (double)(DQueue + DVoxel + DFace + DReg + DTrans + DPost) / DChunks * Ms,
                (double)DTris / DChunks);
        }

        const int64 DTicks = Counters.StreamTicks - LastStreamTicks;
        const int64 FocusTicks = Counters.FocusTicks;
        const int64 FocusUnfocused = Counters.FocusUnfocusedTicks;
        Counters.FocusTicks = 0;
        Counters.FocusUnfocusedTicks = 0;
        if (DTicks > 0)
        {
            const double StreamMs = (double)(Counters.StreamLoopNs - LastStreamNs) / DTicks * Ms;
            const double CollisionMs = LastCollisionCalls > 0
                ? (double)(Counters.CollisionNs - LastCollisionNs) / LastCollisionCalls * Ms : 0.0;
            const double AcceptMs = LastAcceptCalls > 0
                ? (double)(Counters.AcceptNs - LastAcceptNs) / LastAcceptCalls * Ms : 0.0;

            UE_LOG(LogVoxelTerrain, Display,
                TEXT("StreamDiag cost game thread: streaming scan+dispatch %.2f ms/tick (%d ticks) | collision queue %.2f ms/call (%d calls) | chunk accept %.2f ms/chunk (%d chunks)"),
                StreamMs, (int32)DTicks, CollisionMs, (int32)LastCollisionCalls, AcceptMs, (int32)LastAcceptCalls);

            // The two game-thread walks that run in the same ticker and are not part of the scan above: the
            // transition-mask scan (every resident coarse chunk, every tick) and the footprint estimate
            // (every resident chunk's arrays, every tick). Both are O(resident set), so both show up as the
            // window grows.
            const int64 DMaskNs = Counters.MaskScanNs - LastMaskNs;
            const int64 DFootNs = Counters.FootprintNs - LastFootprintNs;
            const int64 DFootCalls = Counters.FootprintCalls - LastFootprintCalls;
            const int64 DUnloadNs = Counters.UnloadNs - LastUnloadNs;
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("StreamDiag cost game thread 2: transition mask %.2f ms/tick | footprint estimate %.2f ms/call (%d calls) | unload scan %.2f ms/tick"),
                (double)DMaskNs / DTicks * Ms,
                DFootCalls > 0 ? (double)DFootNs / DFootCalls * Ms : 0.0, (int32)DFootCalls,
                (double)DUnloadNs / DTicks * Ms);

            // Frames per second over the same report window, from the engine's own game-thread frame
            // counter (GFrameCounter, CoreGlobals.h). The point of the three numbers above is whether
            // streaming is visible in a frame at all, and a cold load now deliberately keeps the worker
            // pool busy - so the frame rate is the readable consequence, and it belongs next to the costs.
            static uint64 LastFrameCounter = 0;
            static double LastReportWall = 0.0;
            const uint64 FrameNow = GFrameCounter;
            const double WallNow = FPlatformTime::Seconds();
            const double Window = LastReportWall > 0.0 ? WallNow - LastReportWall : 0.0;
            if (Window > 0.5)
            {
                // fps alone cannot tell a streaming cost from a draw cost. The resident triangle count is
                // printed next to it so a slow window can be read as "more geometry on screen" instead of
                // "streaming got expensive".
                UE_LOG(LogVoxelTerrain, Display,
                    TEXT("StreamDiag fps: %.1f fps over %.1f s (%d chunk(s) became resident in that window) | resident %d chunks, %d with geometry, %.2f M triangles%s"),
                    (double)(FrameNow - LastFrameCounter) / Window, Window, (int32)WindowChunks,
                    ResidentChunks, ChunksWithGeometry,
                    (double)ResidentTriangles / (1024.0 * 1024.0),
                    FocusUnfocused > 0
                        ? *FString::Printf(TEXT(" | %lld of %lld streaming tick(s) in this window had no window focus -"
                                                " an unfocused window is throttled unless t.IdleWhenNotForeground=0 and"
                                                " EditorSettings bThrottleCPUWhenNotForeground=False are set, and during"
                                                " a map load there is no window at all, so read this together with the"
                                                " frame times"),
                                           (long long)FocusUnfocused, (long long)FocusTicks)
                        : TEXT(""));
            }
            LastFrameCounter = FrameNow;
            LastReportWall = WallNow;
        }

        // What the windows did to the chunks they already had: freed, re-meshed, or generated for nothing.
        // A movement hitch is this line read next to the fps line - a window that streams a thousand chunks
        // while the frame rate falls is streaming, a window that streams nothing and still falls is draw volume.
        const int64 DUnload = Counters.UnloadChunks - LastUnload;
        const int64 DWaste = Counters.WastedChunks - LastWaste;
        const int64 DMaskChunks = Counters.MaskRequeues - LastMaskChunks;
        UE_LOG(LogVoxelTerrain, Display,
            TEXT("StreamDiag churn: %d chunk(s) unloaded, %d coarse chunk(s) re-meshed by a mask change, %d chunk(s) generated and then dropped (%d unloaded in total)"),
            (int32)DUnload, (int32)DMaskChunks, (int32)DWaste, (int32)Counters.UnloadChunks);

        // Coverage gaps: how long a region the streaming wants covered had nothing drawn in it, split by
        // cause. "demanded before they existed" is worker + queue latency (a chunk generated for the first
        // time); "had no geometry during a re-mesh" is the teardown path, the part streaming controls - with
        // Replace Chunk Mesh In Place on that second pair stays at zero while the last column shows the same
        // re-meshes still happening, which is the difference between "no re-mesh work" and "re-mesh work that
        // never opens a hole". "open now" is the last scan's snapshot: demanded cells with no mesh, and the
        // age of the oldest.
        {
            const double GapMs = 1e-6;
            const int64 DCov = Counters.CoverageChunks - LastCoverageChunks;
            const int64 DRemesh = Counters.RemeshGapChunks - LastRemeshGapChunks;
            const int64 DInPlace = Counters.RemeshInPlaceChunks - LastRemeshInPlace;
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("StreamDiag coverage gaps: %d chunk(s) demanded before they existed (mean %.0f ms, max %.0f ms) | %d chunk(s) had no geometry during a re-mesh (mean %.0f ms, max %.0f ms) | %d chunk(s) re-meshed with the old mesh kept, %d of them changed the lattice a coarser chunk is meshed against | open now: %d demanded cell(s) without geometry of their own, %d of them still covered by a coarser resident chunk, oldest %.2f s"),
                (int32)DCov,
                DCov > 0 ? (double)(Counters.CoverageNs - LastCoverageNs) / DCov * GapMs : 0.0,
                (double)Counters.CoverageMaxNs * GapMs,
                (int32)DRemesh,
                DRemesh > 0 ? (double)(Counters.RemeshGapNs - LastRemeshGapNs) / DRemesh * GapMs : 0.0,
                (double)Counters.RemeshGapMaxNs * GapMs,
                (int32)DInPlace,
                (int32)(Counters.RemeshLatticeChanged - LastRemeshLatticeChanged),
                (int32)Counters.GapOpenChunks, (int32)Counters.GapOpenCovered, (double)Counters.GapOpenMaxAgeNs * 1e-9);
        }

        for (int32 L = 0; L < NumLODs; ++L)
        {
            Last[L][0] = Counters.Chunks[L];
            Last[L][1] = Counters.QueueNs[L];
            Last[L][2] = Counters.VoxelNs[L];
            Last[L][3] = Counters.FaceNs[L];
            Last[L][4] = Counters.RegMeshNs[L];
            Last[L][5] = Counters.TransMeshNs[L];
            Last[L][6] = Counters.PostNs[L];
            Last[L][7] = Counters.Tris[L];
        }
        LastStreamNs = Counters.StreamLoopNs;
        LastStreamTicks = Counters.StreamTicks;
        LastCollisionNs = Counters.CollisionNs;
        LastCollisionCalls = Counters.CollisionCalls;
        LastAcceptNs = Counters.AcceptNs;
        LastAcceptCalls = Counters.AcceptCalls;
        LastUnload = Counters.UnloadChunks;
        LastUnloadNs = Counters.UnloadNs;
        LastWaste = Counters.WastedChunks;
        LastCoverageChunks = Counters.CoverageChunks;
        LastCoverageNs = Counters.CoverageNs;
        LastRemeshGapChunks = Counters.RemeshGapChunks;
        LastRemeshGapNs = Counters.RemeshGapNs;
        LastRemeshInPlace = Counters.RemeshInPlaceChunks;
        LastRemeshLatticeChanged = Counters.RemeshLatticeChanged;
        LastMaskChunks = Counters.MaskRequeues;
        LastMaskNs = Counters.MaskScanNs;
        LastFootprintNs = Counters.FootprintNs;
        LastFootprintCalls = Counters.FootprintCalls;
    }
}

// ============================================================
// Chunk 异步生成（自然加载用）
//    ⭐ 主线程收集 Mods 快照，后台不碰主线程数据
//    ⭐ 把 ChunkData 一起传回主线程，供 ApplyEdit 缓存
// ============================================================
namespace
{
    /**
     * Registers a worker task with UVoxelTerrainComponent::WorkerTasksInFlight for its whole lifetime.
     * Declared first in the task body so every exit path, including the "the component is already gone"
     * early return, is counted.
     */
    struct FWorkerTaskGuard
    {
        TSharedPtr<std::atomic<int32>> Counter;

        explicit FWorkerTaskGuard(const TSharedPtr<std::atomic<int32>>& InCounter)
            : Counter(InCounter)
        {
            if (Counter.IsValid()) Counter->fetch_add(1, std::memory_order_acq_rel);
        }

        ~FWorkerTaskGuard()
        {
            if (Counter.IsValid()) Counter->fetch_add(-1, std::memory_order_acq_rel);
        }

        FWorkerTaskGuard(const FWorkerTaskGuard&) = delete;
        FWorkerTaskGuard& operator=(const FWorkerTaskGuard&) = delete;
    };
}

void UVoxelTerrainComponent::SpawnChunkAsyncTask(const FChunkKey& Key, int32 CurrentVersion,
    const TSharedPtr<FChunkMeshJob>& Job)
{
    TWeakObjectPtr<UVoxelTerrainComponent> WeakThis(this);
    TWeakObjectPtr<UVoxelGenerator> WeakVoxelGenerator(this->VoxelGenerator);

    // Timestamp of the dispatch, so the worker can report how long the task sat in the pool queue:
    // a long queue means the machine, not the request budget, is the limit.
    const int64 DispatchNs = VoxelChunkTiming::NowNs();
    TSharedPtr<std::atomic<int32>> InFlight = WorkerTasksInFlight;

    // Remember which transition state we are meshing with, so StreamTick() can notice when a
    // finer neighbour appears or is evicted and rebuild the chunk (rule 2 in VoxelLODUtil.h).
    ChunkTransitionMasks.Add(Key, Job.IsValid() ? Job->TransitionMask : 0);

    // The finer chunks the worker needs were snapshotted on the game thread; the worker only
    // reads those shared pointers and never touches streaming containers.
    Async(EAsyncExecution::ThreadPool,
        [WeakThis, WeakVoxelGenerator, Key, CurrentVersion, Job, DispatchNs, InFlight]()
        {
            const FWorkerTaskGuard Guard(InFlight);

            if (!WeakVoxelGenerator.IsValid() || !WeakThis.IsValid())
            {
                // The dispatch record has to be cleared from the game thread, because nothing else ever will:
                // a key left in RequestedChunks is never re-dispatched (a hole that only shows up when the
                // camera comes back to that place) and it permanently eats one slot of the in-flight budget,
                // which throttles every other window. A dead component takes its records with it; a component
                // whose generator was dropped (cleared in the Details panel, or collected while the world goes
                // away) is the case that would leave the record behind.
                if (WeakThis.IsValid())
                {
                    AsyncTask(ENamedThreads::GameThread, [WeakThis, Key]()
                    {
                        if (auto* Self = WeakThis.Get()) Self->ForgetRequestedChunk(Key);
                    });
                }

                return;
            }

            const int32 Lod = FMath::Clamp(Key.LOD, 0, VoxelLOD::MaxLOD);
            const int64 T0 = VoxelChunkTiming::NowNs();
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.QueueNs[Lod], T0 - DispatchNs);

            FVoxelChunkData ChunkData;
            WeakVoxelGenerator->GenerateChunk(Key.X, Key.Y, Key.Z, Key.LOD, ChunkData);
            const int64 T1 = VoxelChunkTiming::NowNs();
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.VoxelNs[Lod], T1 - T0);

            // ---- high-resolution samples of every transitioned face ----
            VoxelLOD::FTransitionFaceData Faces;
            uint8 Mask = 0;
            if (Job.IsValid())
            {
                Mask = Job->TransitionMask;
                for (int32 Face = 0; Face < VoxelLOD::FaceCount; ++Face)
                {
                    if (!(Mask & (1u << Face))) continue;

                    const FVoxelChunkData* Fine[4];
                    for (int32 i = 0; i < 4; ++i)
                    {
                        const int32 Slot = Job->FaceSource[Face][i];
                        Fine[i] = (Slot >= 0 && Job->Sources.IsValidIndex(Slot))
                            ? Job->Sources[Slot].Get() : nullptr;
                    }

                    if (!VoxelLOD::BuildFineFace(Key, Face, Fine, Faces.Face[Face]))
                    {
                        // No complete face data: meshing a partial transition layer would tear
                        // the seam, so this face falls back to the plain regular boundary.
                        Mask &= (uint8)~(1u << Face);
                        Faces.Face[Face].Weights.Reset();
                    }
                }
            }

            const int64 T2 = VoxelChunkTiming::NowNs();
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.FaceNs[Lod], T2 - T1);

            auto MeshData = MakeShared<FVoxelMeshData, ESPMode::ThreadSafe>();
            // This chunk's corner in the shared LOD0 lattice. The mesher folds it into every crossing
            // instead of the old "mesh chunk-local, then add a float offset" step: a vertex on an LOD
            // interface is now the same float on both sides of that interface.
            const FIntVector OriginL0 = VoxelLOD::L0OriginVector(Key);

            // Read once for this chunk, and record it on the result: the mesher branches on the same
            // cvar internally, so this is the settings this mesh was made under rather than a guess
            // made afterwards from whatever the cvar says now.
            const EVoxelNormalSource NormalSource = FTransvoxelMesher::GetNormalSource();

            // Regular cells first, then the transition slab of each transitioned face: both
            // append to the same vertex pool, which is what makes their shared edges match.
            FTransvoxelMesher::GenerateRegular(
                ChunkData, VoxelConfig::VoxelSize, Key.LOD, Mask, &Faces, OriginL0, *MeshData);

            const int64 T3 = VoxelChunkTiming::NowNs();
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.RegMeshNs[Lod], T3 - T2);

            for (int32 Face = 0; Face < VoxelLOD::FaceCount; ++Face)
            {
                if (!(Mask & (1u << Face))) continue;

                FTransvoxelMesher::GenerateTransitionFace(
                    ChunkData, Faces, Face, Mask, VoxelConfig::VoxelSize, Key.LOD, OriginL0, *MeshData);
            }

            // One shading pass for the whole chunk, slab included. This is where a welded normal is
            // made: the regular boundary layer and this chunk's own transition slab have written
            // their duplicate positions by now, so a single pass over the merged buffer is what lets
            // the two share one normal instead of each averaging only its own triangles. With the
            // default FaceNormal source both generation passes above have already shaded everything,
            // so nothing runs here and the streaming path is byte for byte what it was.
            if (NormalSource == EVoxelNormalSource::FaceNormalWelded)
            {
                FTransvoxelMesher::ApplyFaceNormalsWelded(*MeshData, 0, 0);
            }
            MeshData->NormalSourceUsed = (uint8)NormalSource;

            const int64 T4 = VoxelChunkTiming::NowNs();
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.TransMeshNs[Lod], T4 - T3);

            constexpr float UVScale = 400.f;
            const int32 NumVerts = MeshData->Positions.Num();
            MeshData->UVs.SetNumUninitialized(NumVerts);

            FBox Bounds(ForceInit);
            for (int32 i = 0; i < NumVerts; ++i)
            {
                // Positions are already in the component's space; adding the chunk origin here was
                // the second rounding that put a coarse seam vertex and its fine twin in different
                // tolerance bins under the strict probe.
                const FVector3f& P = MeshData->Positions[i];
                MeshData->UVs[i] = FVector2f(P.X, P.Y) / UVScale;
                Bounds += FVector(P);
            }
            MeshData->Bounds = Bounds;

            const int64 T5 = VoxelChunkTiming::NowNs();
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.PostNs[Lod], T5 - T4);
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.Chunks[Lod], 1);
            VoxelChunkTiming::Add(VoxelChunkTiming::Counters.Tris[Lod], MeshData->Indices.Num());

            // ⭐ 把 ChunkData 一起传回主线程（供 ApplyEdit 读原始密度）
            auto VoxelDataShared = MakeShared<FVoxelChunkData>(MoveTemp(ChunkData));

            AsyncTask(ENamedThreads::GameThread,
                [WeakThis, Key, MeshData, VoxelDataShared, CurrentVersion]()
                {
                    if (auto* Self = WeakThis.Get())
                        Self->OnChunkGenerated(Key, MeshData, VoxelDataShared, CurrentVersion);
                });
        });
}

// ============================================================
// Transition jobs（把"这一格需要哪些更细的邻居"固定成快照，避免 worker 读流送状态）
// ============================================================
uint8 UVoxelTerrainComponent::TransitionMaskFor(const FChunkKey& Key) const
{
    auto IsResident = [&](const FChunkKey& K)
    {
        return ChunkVoxelData.Contains(K);
    };
    return VoxelLOD::ComputeTransitionMask(Key, IsResident);
}

bool UVoxelTerrainComponent::BuildChunkMeshJob(const FChunkKey& Key, FChunkMeshJob& OutJob) const
{
    OutJob.TransitionMask = 0;
    OutJob.SourceKeys.Reset();
    OutJob.Sources.Reset();
    for (int32 f = 0; f < VoxelLOD::FaceCount; ++f)
    {
        for (int32 i = 0; i < 4; ++i) OutJob.FaceSource[f][i] = -1;
    }

    if (Key.LOD <= 0) return true;

    OutJob.TransitionMask = TransitionMaskFor(Key);

    // A finer neighbour that is still being generated means this mask is about to change.
    // Meshing now would open a seam that has to be rebuilt; waiting one tick is cheaper.
    for (int32 Face = 0; Face < VoxelLOD::FaceCount; ++Face)
    {
        FChunkKey Fine[4];
        VoxelLOD::FineFaceChunks(Key, Face, Fine);
        for (int32 i = 0; i < 4; ++i)
        {
            // Sampling against voxel data that is being replaced would bake the previous sampling into a
            // seam that is about to change. This one stays on whatever the coverage policy is: it is about
            // data moving under the mesh, not about how fast the world is filled.
            if (RemeshingChunks.Contains(Fine[i])) return false;

            if (bCoarseCoverFirst)
            {
                // Coarse first: mesh now with no band on this face, and let the mask change re-mesh it in
                // place when the finer neighbour lands. Costs a mesh that is thrown away; buys a far region
                // that is covered from the first seconds of a load instead of after it.
                continue;
            }

            if (RequestedChunks.Contains(Fine[i])) return false;

            // A finer neighbour the windows demand but that has not been asked for yet is a mask this
            // chunk is about to change: meshing now would pay for a full voxel sampling plus a mesh that
            // RebuildChunksWithChangedTransitionMask throws away a few ticks later. A cold load used to
            // spend a fifth of its worker time on exactly those throwaway coarse chunks. Waiting is free
            // for the watertight contract (the coarse side is only built once its fine side exists) and
            // it is what makes LOD0 - the level nearest the player - finish first.
            //
            // A chunk that is already resident is not a reason to wait: its geometry exists, which is what
            // the seam rule needs, and refusing it here would starve this coarse chunk forever, because a
            // resident chunk is never requested again.
            //
            // A finer neighbour the windows will never ask for is not a reason to wait either. Rule 2 drops a
            // chunk that a finer window covers, so such a neighbour never gets voxel data and never gets a
            // mesh: without this second test every coarse chunk touching it defers on every tick, and the
            // window cell it sits in ends up neither resident, requested, nor covered - which is what
            // CountUnsettledChunks reports as an unfilled cell, and what a settled check then reads as
            // "streaming has not settled" instead of naming a meshing defect. Shell-1 windows and MaxLOD 3
            // showed it at LOD2 underground, where a coarse shell row sat permanently behind covered LOD1
            // cells (unfilled cells 9 of 224 / 15 of 141, requested=0, resident frozen 50 s after movement).
            if (!ChunkVoxelData.Contains(Fine[i])
                && !ChunkMeshes.Contains(Fine[i])
                && IsInStreamingWindow(Fine[i])
                && !VoxelLOD::IsCoveredByFiner(Fine[i], CachedWindows))
            {
                return false;
            }
        }
    }

    for (int32 Face = 0; Face < VoxelLOD::FaceCount; ++Face)
    {
        if (!(OutJob.TransitionMask & (1u << Face))) continue;

        FChunkKey Fine[4];
        VoxelLOD::FineFaceChunks(Key, Face, Fine);

        for (int32 i = 0; i < 4; ++i)
        {
            const TSharedPtr<FVoxelChunkData>* Found = ChunkVoxelData.Find(Fine[i]);
            if (!Found || !Found->IsValid())
            {
                OutJob.TransitionMask &= (uint8)~(1u << Face);
                continue;
            }

            // One finer chunk can serve several faces of the same coarse chunk.
            int32 Slot = -1;
            for (int32 s = 0; s < OutJob.SourceKeys.Num(); ++s)
            {
                if (OutJob.SourceKeys[s] == Fine[i]) { Slot = s; break; }
            }
            if (Slot < 0)
            {
                Slot = OutJob.SourceKeys.Num();
                OutJob.SourceKeys.Add(Fine[i]);
                OutJob.Sources.Add(*Found);
            }

            OutJob.FaceSource[Face][i] = Slot;
        }
    }

    return true;
}

bool UVoxelTerrainComponent::RequeueChunk(const FChunkKey& Key)
{
    if (RequestedChunks.Contains(Key)) return false;

    // The replacement is the same work either way; what differs is whether the chunk is on screen while it
    // runs. Tearing it down first is what a visible hole at an LOD switch is made of.
    if (bReplaceChunkMeshInPlace && ChunkMeshes.Contains(Key))
    {
        return RemeshResidentChunkInPlace(Key);
    }

    // Build the replacement first: if the finer sources are still in flight, keep the mesh we
    // already have and let the next tick try again, instead of leaving a hole for a frame.
    TSharedPtr<FChunkMeshJob> Job;
    if (Key.LOD > 0)
    {
        Job = MakeShared<FChunkMeshJob>();
        if (!BuildChunkMeshJob(Key, *Job))
        {
            return false;
        }
    }

    ChunkMeshes.Remove(Key);
    ChunkVoxelData.Remove(Key);
    ChunkTransitionMasks.Remove(Key);
    ChunkLastActiveTime.Add(Key, FPlatformTime::Seconds());

    // The census starts here: from this moment nothing is drawn in this chunk's volume.
    NoteChunkGeometryAbsent(Key, FPlatformTime::Seconds(), true);

    RemoveCollisionForChunk(Key);

    FVoxelSceneProxy* Proxy = static_cast<FVoxelSceneProxy*>(SceneProxy);
    if (Proxy)
    {
        ENQUEUE_RENDER_COMMAND(RemoveVoxelChunk)(
            [Proxy, Key](FRHICommandListImmediate& RHICmdList)
            {
                Proxy->RemoveChunk_RenderThread(RHICmdList, Key);
            });
    }

    const int32 NewVersion = ChunkVersions.FindOrAdd(Key) + 1;
    RequestedChunks.Add(Key);
    SpawnChunkAsyncTask(Key, NewVersion, Job);
    return true;
}

bool UVoxelTerrainComponent::RemeshResidentChunkInPlace(const FChunkKey& Key)
{
    // Only a chunk that already has a mesh can be replaced under itself.
    if (!ChunkMeshes.Contains(Key)) return false;
    if (RequestedChunks.Contains(Key) || RemeshingChunks.Contains(Key)) return false;

    TSharedPtr<FChunkMeshJob> Job;
    if (Key.LOD > 0)
    {
        Job = MakeShared<FChunkMeshJob>();
        if (!BuildChunkMeshJob(Key, *Job))
        {
            return false;   // finer sources not resident: the current mesh stays, retried later
        }
    }

    ChunkLastActiveTime.FindOrAdd(Key) = FPlatformTime::Seconds();

    // Bumped before the dispatch, so the result that lands wins over anything else in flight for this key,
    // and an edit that happens meanwhile wins over this one (its own version bump makes this result lose).
    const int32 NewVersion = ChunkVersions.FindOrAdd(Key) + 1;
    RequestedChunks.Add(Key);
    RemeshingChunks.Add(Key);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshInPlaceChunks, 1);
    SpawnChunkAsyncTask(Key, NewVersion, Job);
    return true;
}

void UVoxelTerrainComponent::NoteChunkGeometryAbsent(const FChunkKey& Key, double Now, bool bTornDown)
{
    // First contact wins: the gap is measured from when the chunk was first noticed as missing, not from
    // the tick its request finally got a slot in the queue. The cause recorded at first contact is kept - a
    // chunk that was torn down by a re-mesh is the part streaming controls, a chunk that never existed is
    // worker and queue latency, and mixing the two would make the report unusable.
    if (const double* Existing = ChunkGeometryAbsentSince.Find(Key))
    {
        if (bTornDown && !ChunkGeometryTornDown.Contains(Key))
        {
            ChunkGeometryTornDown.Add(Key);
        }
        return;
    }
    ChunkGeometryAbsentSince.Add(Key, Now);
    if (bTornDown)
    {
        ChunkGeometryTornDown.Add(Key);
    }
}

void UVoxelTerrainComponent::NoteChunkGeometryArrived(const FChunkKey& Key, double Now, bool bWasTornDownForRemesh)
{
    const double* Since = ChunkGeometryAbsentSince.Find(Key);
    if (!Since) return;

    const int64 GapNs = (int64)((Now - *Since) * 1e9);
    ChunkGeometryAbsentSince.Remove(Key);
    ChunkGeometryTornDown.Remove(Key);

    if (GapNs <= 0) return;

    if (bWasTornDownForRemesh)
    {
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapNs, GapNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapChunks, 1);
        if (GapNs > VoxelChunkTiming::Counters.RemeshGapMaxNs)
        {
            VoxelChunkTiming::Counters.RemeshGapMaxNs = GapNs;
        }
    }
    else
    {
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageNs, GapNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageChunks, 1);
        if (GapNs > VoxelChunkTiming::Counters.CoverageMaxNs)
        {
            VoxelChunkTiming::Counters.CoverageMaxNs = GapNs;
        }
    }
}

int32 UVoxelTerrainComponent::RebuildResidentChunks()
{
    TArray<FChunkKey> Keys;
    Keys.Reserve(ChunkMeshes.Num());
    for (const TPair<FChunkKey, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>>& Pair : ChunkMeshes)
    {
        Keys.Add(Pair.Key);
    }

    RebuildPendingKeys.Empty();
    for (const FChunkKey& Key : Keys)
    {
        RebuildPendingKeys.Add(Key);
    }

    return ContinueResidentRebuild();
}

/**
 * One pass over the chunks a rebuild could not re-request, and the follow-up passes it schedules for
 * itself while any of them is still waiting.
 *
 * Only the pending keys are touched. Re-running the whole resident set instead would re-request the
 * finer voxel data a coarse chunk is built from, so every pass would leave the coarse chunks deferred
 * again - a rebuild that never finishes and that also makes the meshing cost it is meant to measure
 * unrealistically large.
 */
int32 UVoxelTerrainComponent::ContinueResidentRebuild()
{
    int32 Rebuilt = 0;
    int32 Waiting = 0;

    TArray<FChunkKey> Keys;
    Keys.Reserve(RebuildPendingKeys.Num());
    for (const FChunkKey& Key : RebuildPendingKeys)
    {
        Keys.Add(Key);
    }

    for (const FChunkKey& Key : Keys)
    {
        if (!ChunkMeshes.Contains(Key))
        {
            // Nothing resident any more: the streaming pass asks for it again under the current
            // settings on its own, so there is nothing left for this rebuild to do.
            RebuildPendingKeys.Remove(Key);
            continue;
        }

        if (RequestedChunks.Contains(Key))
        {
            // Being generated, so it cannot be re-requested yet. Its task may have been dispatched
            // under the settings this rebuild replaces; once it lands it is idle and the next pass
            // here replaces it.
            ++Waiting;
            continue;
        }

        if (RequeueChunk(Key))
        {
            RebuildPendingKeys.Remove(Key);
            ++Rebuilt;
        }
        else
        {
            // A coarse chunk that kept its mesh because its finer voxel sources are not resident
            // yet. Those are exactly the chunks that carry a transition slab, i.e. the ones a seam
            // lives on, so skipping them silently leaves the measured set half migrated.
            ++Waiting;
        }
    }

    if (Waiting > 0)
    {
        if (!bRebuildRetrying)
        {
            bRebuildRetrying = true;
            RebuildRetriesLeft = RebuildRetriesMax;
        }

        if (RebuildRetriesLeft > 0)
        {
            --RebuildRetriesLeft;
            RebuildRetryDueTime = FPlatformTime::Seconds() + 2.0;
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("RebuildChunks: %d re-meshed, %d still waiting (already generating, or their finer voxel "
                     "sources are not resident yet); retry pass in 2.0 s, %d of %d left"),
                Rebuilt, Waiting, RebuildRetriesLeft, RebuildRetriesMax);
        }
        else
        {
            bRebuildRetrying = false;
            UE_LOG(LogVoxelTerrain, Warning,
                TEXT("RebuildChunks: %d chunk(s) still not re-meshed after %d retry pass(es); they keep the mesh "
                     "they were given under the previous settings"),
                Waiting, RebuildRetriesMax);
        }
    }
    else
    {
        if (bRebuildRetrying)
        {
            bRebuildRetrying = false;
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("RebuildChunks: every resident chunk is now meshed under normal source %d weld method %d"),
                (int32)FTransvoxelMesher::GetNormalSource(), (int32)FTransvoxelMesher::GetNormalWeldMethod());
        }
    }

    return Rebuilt;
}

void UVoxelTerrainComponent::ScheduleSelfTest(float DelaySeconds, int32 Runs, int32 MaxLodToCheck, int32 DetailReports)
{
    SelfTestDetail = FMath::Clamp(DetailReports, 0, 64);
    bAutoSelfTest = true;
    SelfTestMaxLOD = FMath::Clamp(MaxLodToCheck, 0, VoxelLOD::MaxLOD);
    AutoSelfTestDelay = FMath::Max(1.f, DelaySeconds);
    AutoSelfTestRuns = FMath::Max(1, Runs);
    AutoSelfTestRunsLeft = AutoSelfTestRuns;
    SelfTestDueTime = FPlatformTime::Seconds() + (double)AutoSelfTestDelay;

    UE_LOG(LogVoxelTerrain, Display, TEXT("SelfTest: scheduled %d run(s) in %.1f s"),
        AutoSelfTestRuns, AutoSelfTestDelay);
}

void UVoxelTerrainComponent::AddPendingViewMove(double DueTime, const FVector& Offset, bool bSweep, bool bKeepInAir)
{
    FPendingViewMove Move;
    Move.DueTime = DueTime;
    Move.Offset = Offset;
    Move.bSweep = bSweep;
    Move.bKeepInAir = bKeepInAir;
    PendingViewMoves.Add(Move);
}

void UVoxelTerrainComponent::ScheduleBenchEdit(double DueTime, float RadiusWorldUnits, int32 Iterations)
{
    BenchEditDueTime = DueTime;
    BenchEditRadius = FMath::Clamp(RadiusWorldUnits, 50.0f, 2000.0f);
    BenchEditIterations = FMath::Clamp(Iterations, 1, 64);

    UE_LOG(LogVoxelTerrain, Display, TEXT("BenchEdit: scheduled %d edit pair(s) of radius %.0f cm in %.1f s"),
        BenchEditIterations, BenchEditRadius, BenchEditDueTime - FPlatformTime::Seconds());
}

void UVoxelTerrainComponent::ScheduleBenchEditSpread(double DueTime, float RadiusWorldUnits, int32 Pairs, const FVector& Centre)
{
    BenchSpreadDueTime = DueTime;
    BenchSpreadStartSeconds = 0.0;
    BenchSpreadRadius = FMath::Clamp(RadiusWorldUnits, 50.0f, 2000.0f);
    BenchSpreadLeft = FMath::Clamp(Pairs, 1, 512);
    BenchSpreadIndex = 0;
    BenchSpreadCentre = Centre;

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("BenchEdit spread: %d edit pair(s) of radius %.0f cm around (%.0f, %.0f, %.0f) queued, one pair per streaming tick in %.1f s."),
        BenchSpreadLeft, BenchSpreadRadius, Centre.X, Centre.Y, Centre.Z, DueTime - FPlatformTime::Seconds());
}

void UVoxelTerrainComponent::ScheduleQuit(double DueTime)
{
    QuitDueTime = DueTime;

    UE_LOG(LogVoxelTerrain, Display, TEXT("AutoQuit: session ends in %.1f s"),
        QuitDueTime - FPlatformTime::Seconds());
}

void UVoxelTerrainComponent::ScheduleResidentRebuild(double DueTime, int32 NormalSource, int32 WeldMethod)
{
    // Kept in due-time order: one command line can queue several re-meshes, and they have to run in the
    // order they were written or the settings they switch would be applied out of sequence.
    int32 InsertAt = QueuedRebuilds.Num();
    for (int32 i = 0; i < QueuedRebuilds.Num(); ++i)
    {
        if (QueuedRebuilds[i].DueTime > DueTime)
        {
            InsertAt = i;
            break;
        }
    }

    FQueuedChunkRebuild Job;
    Job.DueTime = DueTime;
    Job.NormalSource = NormalSource;
    Job.WeldMethod = WeldMethod;
    QueuedRebuilds.Insert(Job, InsertAt);

    UE_LOG(LogVoxelTerrain, Display, TEXT("AutoRebuildChunks: %d resident chunk mesh(es) re-mesh in %.1f s%s%s"),
        ChunkMeshes.Num(), DueTime - FPlatformTime::Seconds(),
        NormalSource >= 0 ? TEXT(" (switching the mesher settings first)") : TEXT(""),
        WeldMethod >= 0 ? TEXT(" and weld method") : TEXT(""));
}

void UVoxelTerrainComponent::ScheduleStreamRadius(double DueTime, int32 XY, int32 Z, int32 Shell, int32 MaxLod)
{
    StreamRadiusDueTime = DueTime;
    PendingRadiusXY = FMath::Max(1, XY);
    PendingRadiusZ = FMath::Max(1, Z);
    PendingShell = FMath::Max(1, Shell);
    PendingMaxLod = (MaxLod >= 0) ? FMath::Clamp(MaxLod, 0, VoxelLOD::MaxLOD) : -1;

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("AutoStreamRadius: switching to LOD0 %d x %d chunks, shell %d, max LOD %d in %.1f s (now %d x %d, shell %d, max LOD %d, %d resident chunks)"),
        PendingRadiusXY, PendingRadiusZ, PendingShell,
        PendingMaxLod >= 0 ? PendingMaxLod : StreamingMaxLOD,
        DueTime - FPlatformTime::Seconds(),
        LOD0RadiusChunksXY, LOD0RadiusChunksZ, LODShellChunks, StreamingMaxLOD, ChunkMeshes.Num());
}

void UVoxelTerrainComponent::ScheduleCoverageAlign(double DueTime, int32 Mode)
{
    PendingAlignMode = (Mode != 0) ? 1 : 0;
    AlignPolicyDueTime = DueTime;

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("AlignPolicy: coverage alignment becomes mode %d (%s) in %.1f s (now mode %d, %d resident chunks). "
             "Read the next StreamDiag LOD lines for the window bounds and align= each level actually got."),
        PendingAlignMode,
        PendingAlignMode == 0 ? TEXT("two chunks per level") : TEXT("2^(MaxLOD-LOD)"),
        DueTime - FPlatformTime::Seconds(),
        CoverageAlignMode, ChunkMeshes.Num());
}

TArray<VoxelLOD::FLODWindow> UVoxelTerrainComponent::BuildCoverageWindows(
    int32 RadiusXY, int32 RadiusZ, int32 Shell, int32 MaxLod,
    const FVector& ViewWorldPos, int32 AlignMode) const
{
    const int32 EffMaxLod = FMath::Clamp(MaxLod, 0, VoxelLOD::MaxLOD);

    TArray<VoxelLOD::FLODWindow> Windows;
    VoxelLOD::BuildLODWindows(
        FIntVector(FMath::Max(1, RadiusXY), FMath::Max(1, RadiusXY), FMath::Max(1, RadiusZ)),
        FMath::Max(1, Shell), EffMaxLod, Windows);

    const FIntVector Base = WorldToBaseChunk(ViewWorldPos);
    for (VoxelLOD::FLODWindow& W : Windows)
    {
        const int32 S = VoxelLOD::CoveredBaseChunks(W.LOD);
        for (int32 a = 0; a < 3; ++a)
        {
            const int32 CameraAtThisLOD = VoxelLOD::FloorDiv(Base[a], S);
            W.Lo[a] += CameraAtThisLOD;
            W.Hi[a] += CameraAtThisLOD;
        }

        // Aligned in absolute chunk indices, which is where the coverage rule is decided, and with the LOD
        // the windows were actually built for, so a memory guard cut cannot leave a window rounded for a
        // level that is no longer streamed.
        VoxelLOD::AlignWindowForCoverage(W, EffMaxLod, AlignMode);
    }

    // Coverage is decided by the finer window, so aligning a window is not enough to keep the interface
    // between two levels existent: the coarser window also has to keep a chunk of its own outside the
    // footprint of the finer one. Without this, a shell of 1 puts an LOD-L chunk directly against a region
    // that only chunks two levels finer cover, and the mesher cracks or skips that face group.
    VoxelLOD::EnsureNestingMargin(Windows, EffMaxLod, AlignMode, FMath::Max(0, MinNestingMarginChunks));

    return Windows;
}

void UVoxelTerrainComponent::LogCoverageAlignment() const
{
    UWorld* World = GetWorld();
    APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
    APawn* Pawn = PC ? PC->GetPawnOrSpectator() : nullptr;
    AActor* Owner = GetOwner();
    const FVector ViewPos = Pawn ? Pawn->GetActorLocation()
        : (Owner ? Owner->GetActorLocation() : FVector::ZeroVector);

    // The same effective configuration the streaming tick would use, recomputed rather than read from the
    // last tick so the command also answers before the world has streamed anything.
    const int32 MaxLod = FMath::Clamp(StreamingMaxLOD, 0, VoxelLOD::MaxLOD);
    const int32 Cut = FMath::Max(0, GuardCutLevel);
    const int32 EffMaxLod = FMath::Max(0, MaxLod - FMath::Min(Cut, MaxLod));
    const int32 EffRadiusXY = FMath::Max(1, LOD0RadiusChunksXY - FMath::Max(0, Cut - MaxLod));
    const int32 EffRadiusZ = FMath::Max(1, LOD0RadiusChunksZ - FMath::Max(0, Cut - MaxLod));

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("AlignPolicy: mode %d (%s) active; streaming LOD0 radius %d x %d x %d chunks, shell %d, nesting margin %d, max LOD %d%s."),
        CoverageAlignMode,
        CoverageAlignMode == 0 ? TEXT("two chunks per level") : TEXT("2^(MaxLOD-LOD)"),
        EffRadiusXY, EffRadiusXY, EffRadiusZ, FMath::Max(1, LODShellChunks),
        FMath::Max(0, MinNestingMarginChunks), EffMaxLod,
        Cut > 0 ? TEXT(" (memory guard cut level applied)") : TEXT(""));

    for (int32 Mode = 0; Mode <= 1; ++Mode)
    {
        const TArray<VoxelLOD::FLODWindow> Windows =
            BuildCoverageWindows(EffRadiusXY, EffRadiusZ, LODShellChunks, EffMaxLod, ViewPos, Mode);

        int64 TotalSlots = 0;
        FString Parts;
        for (const VoxelLOD::FLODWindow& W : Windows)
        {
            const int64 Slots = (int64)(W.Hi[0] - W.Lo[0]) * (int64)(W.Hi[1] - W.Lo[1]) * (int64)(W.Hi[2] - W.Lo[2]);
            TotalSlots += Slots;
            Parts += FString::Printf(TEXT(" | LOD%d [%d..%d)x[%d..%d)x[%d..%d) align=%d margin=%d %lld slots"),
                W.LOD, W.Lo[0], W.Hi[0], W.Lo[1], W.Hi[1], W.Lo[2], W.Hi[2],
                VoxelLOD::CoverageAlignment(W.LOD, EffMaxLod, Mode),
                W.LOD > 0 ? VoxelLOD::WindowNestingMargin(W, Windows[W.LOD - 1]) : 0, Slots);
        }

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("AlignPolicy mode %d (%s): %lld window slot(s)%s"),
            Mode,
            Mode == 0 ? TEXT("two chunks per level") : TEXT("2^(MaxLOD-LOD)"),
            TotalSlots, *Parts);
    }

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("AlignPolicy: slots are window cells, not resident chunks - covered-by-finer cells are dropped "
             "and the real resident set is reported by the next StreamDiag LOD lines."));
}

FString UVoxelTerrainComponent::DescribeVoxelAt(const FVector& WorldPos) const
{
    const FIntVector Base = WorldToBaseChunk(WorldPos);

    // Chunk-local LOD0 sample coordinate, in the [-1, ChunkSize+1] range the padded array covers.
    auto LocalCoord = [](double WorldCoord, int32 ChunkIndex)
    {
        const int32 VoxelWorldIndex = FMath::FloorToInt32((float)(WorldCoord / VoxelConfig::VoxelSize));
        return FMath::Clamp(VoxelWorldIndex - ChunkIndex * VoxelConfig::ChunkSize, -1, VoxelConfig::ChunkSize + 1);
    };

    const int32 LX = LocalCoord(WorldPos.X, Base.X);
    const int32 LY = LocalCoord(WorldPos.Y, Base.Y);
    const int32 LZ = LocalCoord(WorldPos.Z, Base.Z);

    const FChunkKey Key(Base.X, Base.Y, Base.Z, 0);
    const TSharedPtr<FVoxelChunkData>* DataPtr = ChunkVoxelData.Find(Key);
    if (!DataPtr || !DataPtr->IsValid())
    {
        return FString::Printf(TEXT("nothing: chunk (%d, %d, %d) at LOD0 is not resident"), Base.X, Base.Y, Base.Z);
    }

    const FVoxelChunkData& Data = **DataPtr;
    const FVoxel& V = Data.At(LX, LY, LZ);
    // SurfaceAt holds the column's terrain surface Z minus one voxel (VoxelGenerator writes it that way).
    const float SurfaceZ = Data.SurfaceAt(LX + VoxelConfig::PaddedOffset, LY + VoxelConfig::PaddedOffset)
        + VoxelConfig::VoxelSize;

    return FString::Printf(
        TEXT("%s at chunk (%d, %d, %d) local (%d, %d, %d), weight %d; the terrain surface of that column is at Z %.0f cm, "
             "i.e. this position is %.1f m %s the surface"),
        V.IsSolid() ? TEXT("SOLID rock") : TEXT("open air"),
        Base.X, Base.Y, Base.Z, LX, LY, LZ, (int32)V.Weight,
        SurfaceZ, FMath::Abs(WorldPos.Z - SurfaceZ) / 100.0,
        WorldPos.Z < SurfaceZ ? TEXT("below") : TEXT("above"));
}

void UVoxelTerrainComponent::ProbeVoxelAt(const FVector& WorldPos)
{
    UE_LOG(LogVoxelTerrain, Display, TEXT("ProbeAt (%.0f, %.0f, %.0f): %s"),
        WorldPos.X, WorldPos.Y, WorldPos.Z, *DescribeVoxelAt(WorldPos));
}

bool UVoxelTerrainComponent::IsPositionInsideSolid(const FVector& WorldPos) const
{
    const FIntVector Base = WorldToBaseChunk(WorldPos);
    auto LocalCoord = [](double WorldCoord, int32 ChunkIndex)
    {
        const int32 VoxelWorldIndex = FMath::FloorToInt32((float)(WorldCoord / VoxelConfig::VoxelSize));
        return FMath::Clamp(VoxelWorldIndex - ChunkIndex * VoxelConfig::ChunkSize, -1, VoxelConfig::ChunkSize + 1);
    };

    const FChunkKey Key(Base.X, Base.Y, Base.Z, 0);
    const TSharedPtr<FVoxelChunkData>* DataPtr = ChunkVoxelData.Find(Key);
    if (!DataPtr || !DataPtr->IsValid()) return false;

    return (*DataPtr)->At(LocalCoord(WorldPos.X, Base.X), LocalCoord(WorldPos.Y, Base.Y), LocalCoord(WorldPos.Z, Base.Z)).IsSolid();
}

// What one edit costs: ApplyEdit touches the chunks a brush overlaps and re-meshes only the cells the
// brush reached, so the interesting split is between the sweep itself (density filter + re-cutting those
// cells) and re-deriving the normals of the mesh it just rebuilt. The second one depends on the normal
// source: FlatFaceNormal reshades only the triangles the sweep appended, while FaceNormal rewalks every
// triangle of every chunk the brush touched, which is the cost this measures.
void UVoxelTerrainComponent::RunBenchEdit(float RadiusWorldUnits, int32 Iterations)
{
    const float Radius = FMath::Clamp(RadiusWorldUnits, 50.0f, 2000.0f);
    const int32 Steps = FMath::Clamp(Iterations, 1, 64);

    UWorld* World = GetWorld();

    FVector At = GetComponentLocation();
    if (World)
    {
        if (APlayerController* PC = World->GetFirstPlayerController())
        {
            if (APawn* Pawn = PC->GetPawnOrSpectator())
            {
                At = Pawn->GetActorLocation();
            }
        }
    }
    At.Z -= 150.0f;

    FTransvoxelMesher::ResetPartialTimings();
    VoxelChunkTiming::ResetEditCounters();
    const double T0 = FPlatformTime::Seconds();

    int32 Edits = 0;
    for (int32 i = 0; i < Steps; ++i)
    {
        // A fresh spot per iteration, so every edit really changes the density instead
        // of writing the same weights over the same cells twice.
        const FVector Spot = At + FVector((float)(i % 4) * 600.0f, (float)(i / 4) * 600.0f, 0.0f);
        ApplyEdit(Spot, Radius, false);
        ApplyEdit(Spot, Radius, true);
        Edits += 2;
    }

    const double DrainT0 = FPlatformTime::Seconds();
    const int32 StaleChunks = DirtyCollisionChunks.Num();
    int32 DrainSlices = 0;
    while (DirtyCollisionChunks.Num() > 0 && DrainSlices < 256)
    {
        // Drained the way the collision ticker would drain it - one budget slice per frame - so the
        // number of slices is also the number of frames the ground would have spent catching up.
        ProcessDirtyCollisionRebuilds();
        ++DrainSlices;
    }
    const double DrainMs = (FPlatformTime::Seconds() - DrainT0) * 1000.0;

    const double Elapsed = (FPlatformTime::Seconds() - T0) * 1000.0;
    const FTransvoxelMesher::FPartialTimings P = FTransvoxelMesher::GetPartialTimings();
    const double Rebuilt = P.SweepMs + P.ShadingMs;

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("BenchEdit: %d edits of radius %.0f cm around (%.0f, %.0f, %.0f), normal source %d."),
        Edits, Radius, At.X, At.Y, At.Z, (int32)FTransvoxelMesher::GetNormalSource());
    UE_LOG(LogVoxelTerrain, Display,
        TEXT("  partial re-mesh calls=%d  cells swept=%lld  triangles kept=%lld  appended=%lld  vertices=%lld"),
        P.Calls, P.CellsSwept, P.KeptTris, P.NewTris, P.Verts);
    UE_LOG(LogVoxelTerrain, Display,
        TEXT("  filter + re-mesh %.1f ms  shading %.1f ms (%.1f%% of the re-mesh)  re-mesh total %.1f ms  all edits %.1f ms  (%.1f ms per edit)"),
        P.SweepMs, P.ShadingMs, Rebuilt > 0.0 ? 100.0 * P.ShadingMs / Rebuilt : 0.0,
        Rebuilt, Elapsed, Edits ? Elapsed / (double)Edits : 0.0);

    // Where the difference between "all edits" and "re-mesh total" actually went.
    VoxelChunkTiming::ReportEdits();

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("BenchEdit deferred collision: %d chunk(s) left stale by the burst, drained in %d tick slice(s) (budget %d per tick), %.1f ms total (%.1f ms per slice) - that work is no longer in the click frame."),
        StaleChunks, DrainSlices,
        FMath::Clamp(CollisionRebuildsPerTick, 1, 64),
        DrainMs, DrainSlices > 0 ? DrainMs / (double)DrainSlices : 0.0);
}

UVoxelTerrainComponent::FStreamingFootprint UVoxelTerrainComponent::EstimateStreamingFootprint() const
{
    // Timed: this walks every resident chunk's arrays and it runs every streaming tick.
    const int64 FootprintT0 = VoxelChunkTiming::NowNs();
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.FootprintCalls, 1);

    FStreamingFootprint F;
    F.ResidentChunks = ChunkMeshes.Num();
    F.InFlightChunks = RequestedChunks.Num();

    // Measured from the arrays themselves rather than from a chunk count: an LOD2 chunk and an LOD0
    // chunk cost the same per chunk here (the cache is a fixed 67^3 grid at every LOD), but the meshes
    // are not comparable, and only the arrays know what either of them actually allocated.
    for (const TPair<FChunkKey, TSharedPtr<FVoxelChunkData>>& Pair : ChunkVoxelData)
    {
        if (Pair.Value.IsValid()) F.VoxelBytes += Pair.Value->GetAllocatedBytes();
    }
    for (const TPair<FChunkKey, TSharedPtr<FVoxelMeshData>>& Pair : ChunkMeshes)
    {
        if (!Pair.Value.IsValid()) continue;
        F.MeshBytes += Pair.Value->GetAllocatedBytes();

        const int32 Tris = Pair.Value->Indices.Num() / 3;
        if (Tris > 0)
        {
            ++F.ChunksWithGeometry;
            F.ResidentTriangles += Tris;
            const int32 Lod = FMath::Clamp(Pair.Key.LOD, 0, VoxelLOD::MaxLOD);
            ++F.ChunksWithGeometryByLOD[Lod];
            F.ResidentTrianglesByLOD[Lod] += Tris;
        }
    }

    F.TotalBytes = F.VoxelBytes + F.MeshBytes;

    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.FootprintNs,
        VoxelChunkTiming::NowNs() - FootprintT0);
    return F;
}

void UVoxelTerrainComponent::QueryMemoryHeadroom(int64& OutCommitFreeBytes, int64& OutPhysicalFreeBytes) const
{
    // System-wide numbers, which is what an allocation failure is decided by: the terrain is not the
    // only process on the machine, and AvailableVirtual is min(free virtual, free page file).
    const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();

    OutCommitFreeBytes = (int64)Stats.AvailableVirtual;
    OutPhysicalFreeBytes = (int64)Stats.AvailablePhysical;
}

UVoxelTerrainComponent::FGuardDecision UVoxelTerrainComponent::UpdateStreamingMemoryGuard(double Now, int32 MaxLod,
    const FStreamingFootprint& Footprint, int64 CommitFreeBytes, int64 PhysicalFreeBytes)
{
    FGuardDecision Decision;

    const int64 ReserveBytes = (int64)FMath::Max(128, MemoryGuardReserveMB) * 1024LL * 1024LL;

    // bStreamingMemoryGuard can also be flipped from the details panel, not just from
    // VoxelTerrain.MemoryGuard, so the ladder is cleared here as well.
    if (!bStreamingMemoryGuard && GuardCutLevel != 0)
    {
        GuardCutLevel = 0;
        bGuardEngagedLogged = false;
    }

    // What the terrain is holding, for the log. EstimateStreamingFootprint counts the CPU-side arrays; the
    // scene proxy keeps a second, GPU-side copy of every chunk mesh (FPositionVertexBuffer,
    // FStaticMeshVertexBuffer, FColorVertexBuffer and an index buffer per chunk) and the collision sections
    // hold cooked physics data. Those are not added to the test below on purpose:
    //
    //   CommitFree = CommitLimit - (engine baseline + terrain total)
    //   Spare      = CommitLimit - engine baseline - Reserve          (the terrain's budget)
    //
    // so "CommitFree < Reserve" is exactly "terrain total > Spare": the terrain is over its budget. That is
    // also why the terrain's own byte count does not belong on the same side of the comparison - adding it
    // asks for CommitFree < Reserve + terrain, which is terrain > Spare/2 (and with a mirror of the mesh
    // counted too, terrain > Spare/3), so the guard starts giving up shells while there is still room for
    // them. The GPU-side mirror and the collision data are already subtracted from CommitFree by the
    // operating system; adding them again charges the terrain twice.
    //
    // The same algebra is what keeps the guard from cutting for somebody else's working set: when the
    // terrain is small, CommitFree is large, and the test cannot fire.
    Decision.bCommitTight = bStreamingMemoryGuard && (CommitFreeBytes < ReserveBytes);

    // In flight counts against the cap because those chunks are about to become resident.
    Decision.bOverChunkCap = (MaxResidentChunks > 0)
        && (Footprint.ResidentChunks + Footprint.InFlightChunks >= MaxResidentChunks);

    Decision.bBlockRequests = Decision.bCommitTight || Decision.bOverChunkCap;

    // Cut ladder: one step per LOD shell given up (cheapest geometry, biggest radius, fewest chunks per
    // cell), and only after every shell is gone does it start shortening the window radii.
    const int32 MaxCut = MaxLod + FMath::Max(0, FMath::Min(LOD0RadiusChunksXY, LOD0RadiusChunksZ) - 1);

    if (Decision.bBlockRequests)
    {
        // With the guard switched off the ladder is frozen - that is what a fixed resident-set baseline
        // needs - but MaxResidentChunks is an explicit setting and still gates requests.
        if (!bStreamingMemoryGuard)
        {
            return Decision;
        }

        if (GuardCutLevel >= MaxCut)
        {
            return Decision; // nothing left to give up; the request gate holds the line
        }

        // One step per tick would outrun the reclaim it causes: a freed chunk returns its commit to the
        // allocator at once, but its working set and the render thread's copy of its buffers come back to
        // the operating system over the following frames. Cutting again before that shows up means cutting
        // twice for the same pressure, which is how a guard ends up streaming a third of the world it was
        // asked to. Three ticks between steps is enough to see the effect and still reaches the deepest cut
        // in about a second and a half.
        constexpr double MinCutIntervalSeconds = 0.48;
        if (Now - GuardLastCutTime < MinCutIntervalSeconds)
        {
            return Decision;
        }
        GuardLastCutTime = Now;

        ++GuardCutLevel;

        const int32 EffMaxLod = FMath::Max(0, MaxLod - FMath::Min(GuardCutLevel, MaxLod));
        const int32 RadiusCut = FMath::Max(0, GuardCutLevel - MaxLod);

        UE_LOG(LogVoxelTerrain, Warning,
            TEXT("Streaming guard: cut level %d - %.2f GiB of commit headroom left, under the %d MB reserve: the terrain is holding %.2f GiB in %d resident chunks (%d in flight) and the process has no room left for another one%s. Physical free: %.2f GiB. Streaming at MaxLOD=%d, LOD0 radius %d x %d x %d."),
            GuardCutLevel,
            (double)CommitFreeBytes / (1024.0 * 1024.0 * 1024.0),
            MemoryGuardReserveMB,
            (double)Footprint.TotalBytes / (1024.0 * 1024.0 * 1024.0),
            Footprint.ResidentChunks, Footprint.InFlightChunks,
            Decision.bOverChunkCap ? TEXT(" (MaxResidentChunks exceeded)") : TEXT(""),
            (double)PhysicalFreeBytes / (1024.0 * 1024.0 * 1024.0),
            EffMaxLod,
            FMath::Max(1, LOD0RadiusChunksXY - RadiusCut),
            FMath::Max(1, LOD0RadiusChunksXY - RadiusCut),
            FMath::Max(1, LOD0RadiusChunksZ - RadiusCut));

        bGuardEngagedLogged = true;
        return Decision;
    }

    // Relaxing is deliberately slower and duller than cutting, and the margin has to be bigger than the
    // one that triggered the cut. Freed terrain does not behave like freed memory on Windows: the allocator
    // keeps the pages, so the process-wide commit number barely moves when a shell is dropped, while the
    // page file itself grows and shrinks under load. A margin the size of the reclaim a cut produced lets
    // the guard re-grow into the same wall a few seconds later and cut again - a sawtooth that spends its
    // time regenerating chunks. 1.5 GiB is "something else on the machine gave real memory back", and the
    // 30 s cooldown means a relax is a decision, not an oscillation.
    constexpr double RelaxCooldownSeconds = 30.0;
    const int64 RelaxMarginBytes = (int64)FMath::Max(512, FMath::Max(128, MemoryGuardReserveMB) * 2) * 1024LL * 1024LL;

    if (GuardCutLevel > 0
        && CommitFreeBytes >= ReserveBytes + RelaxMarginBytes
        && Now - GuardLastRelaxTime >= RelaxCooldownSeconds)
    {
        --GuardCutLevel;
        GuardLastRelaxTime = Now;
        bGuardEngagedLogged = false;

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("Streaming guard: relaxed to cut level %d (commit headroom %.2f GiB, terrain holding %.2f GiB in %d resident chunks)."),
            GuardCutLevel,
            (double)CommitFreeBytes / (1024.0 * 1024.0 * 1024.0),
            (double)Footprint.TotalBytes / (1024.0 * 1024.0 * 1024.0),
            Footprint.ResidentChunks);
    }

    return Decision;
}

void UVoxelTerrainComponent::ReportStreamingMemory() const
{
    const FStreamingFootprint F = EstimateStreamingFootprint();

    int64 CommitFree = 0;
    int64 PhysicalFree = 0;
    QueryMemoryHeadroom(CommitFree, PhysicalFree);

    const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();

    auto GiB = [](int64 Bytes) -> double { return (double)Bytes / (1024.0 * 1024.0 * 1024.0); };

    // Per-chunk constants, printed because they are the arithmetic the user can actually act on:
    // resident chunks x this = the voxel cache term.
    const int64 VoxelBytesPerChunk = (int64)VoxelConfig::PaddedStride * VoxelConfig::PaddedStride * VoxelConfig::PaddedStride * (int64)sizeof(FVoxel);
    const int64 SurfaceBytesPerChunk = (int64)VoxelConfig::PaddedStride * VoxelConfig::PaddedStride * (int64)sizeof(float);

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("Terrain memory: resident %d chunks, in flight %d | voxel cache %.2f GiB (%lld B voxels + %lld B surface grid per chunk) | CPU mesh %.2f GiB | terrain total %.2f GiB"),
        F.ResidentChunks, F.InFlightChunks,
        GiB(F.VoxelBytes), VoxelBytesPerChunk, SurfaceBytesPerChunk,
        GiB(F.MeshBytes), GiB(F.TotalBytes));

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("Terrain draw volume: %d of %d resident chunk(s) have geometry, %.2f M triangles (%.0f triangles per chunk with geometry)."),
        F.ChunksWithGeometry, F.ResidentChunks,
        (double)F.ResidentTriangles / (1024.0 * 1024.0),
        F.ChunksWithGeometry > 0 ? (double)F.ResidentTriangles / F.ChunksWithGeometry : 0.0);

    // Where that draw volume lives. This is the number that decides an LOD0 radius change:
    // `4 1 3` and `8 2 2` can carry the same view distance while putting different areas into different
    // LODs, and only the per-LOD split says whether the triangles went down or up.
    {
        FString Parts;
        for (int32 L = 0; L <= VoxelLOD::MaxLOD; ++L)
        {
            if (F.ChunksWithGeometryByLOD[L] == 0) continue;
            Parts += FString::Printf(TEXT("LOD%d: %d chunk(s) with geometry, %.2f M tri; "),
                L, F.ChunksWithGeometryByLOD[L],
                (double)F.ResidentTrianglesByLOD[L] / (1024.0 * 1024.0));
        }
        UE_LOG(LogVoxelTerrain, Display, TEXT("Terrain draw volume by LOD: %s"), *Parts);
    }

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("Terrain memory: process physical %.2f GiB, process commit %.2f GiB (peak commit %.2f GiB) | system headroom commit %.2f GiB, physical %.2f GiB | guard %s, cut level %d, streaming MaxLOD %d, radius cut %d, reserve %d MB"),
        GiB((int64)Stats.UsedPhysical),
        GiB((int64)Stats.UsedVirtual),
        GiB((int64)Stats.PeakUsedVirtual),
        GiB(CommitFree), GiB(PhysicalFree),
        bStreamingMemoryGuard ? TEXT("on") : TEXT("off"),
        GuardCutLevel, GuardActiveMaxLOD, GuardRadiusCut, FMath::Max(128, MemoryGuardReserveMB));
}

void UVoxelTerrainComponent::SetStreamingMemoryGuard(bool bEnable)
{
    bStreamingMemoryGuard = bEnable;
    GuardCutLevel = 0;
    GuardLastCutTime = 0.0;
    GuardLastRelaxTime = 0.0;
    bGuardEngagedLogged = false;

    UE_LOG(LogVoxelTerrain, Display,
        TEXT("VoxelTerrain: streaming memory guard %s (resident set is now %s the operating system's headroom)."),
        bEnable ? TEXT("on") : TEXT("off"),
        bEnable ? TEXT("limited by") : TEXT("limited only by the streaming properties"));
}

bool UVoxelTerrainComponent::IsInStreamingWindow(const FChunkKey& Key) const
{
    if (CachedWindows.Num() <= 0) return true;   // nothing streamed yet: assume everything is wanted

    const int32 L = FMath::Clamp(Key.LOD, 0, CachedWindows.Num() - 1);
    return CachedWindows[L].Contains(Key);
}

int32 UVoxelTerrainComponent::RebuildChunksWithChangedTransitionMask()
{
    if (StreamingMaxLOD <= 0) return 0;

    TArray<FChunkKey> Rebuild;
    for (const auto& Pair : ChunkMeshes)
    {
        const FChunkKey& Key = Pair.Key;
        if (Key.LOD <= 0) continue;
        if (RequestedChunks.Contains(Key)) continue;

        // A coarse chunk the streaming pass is no longer building - the guard dropped its LOD shell, or a
        // radius cut put it outside every window - is about to be reclaimed by the unload rule. Re-meshing
        // it would pay for geometry that is being freed, and RequeueChunk would hand back the request the
        // guard has just stopped filling.
        if (!IsInStreamingWindow(Key)) continue;

        const uint8 Now = TransitionMaskFor(Key);
        const uint8* Stored = ChunkTransitionMasks.Find(Key);
        if (Stored && *Stored == Now) continue;

        // A replacement for this chunk is already on its way; re-dispatching it on every tick would pay
        // for the same chunk several times and would keep the census from ever settling.
        if (RemeshingChunks.Contains(Key)) continue;

        Rebuild.Add(Key);
    }

    for (const FChunkKey& Key : Rebuild)
    {
        RequeueChunk(Key);
    }

    return Rebuild.Num();
}

void UVoxelTerrainComponent::InvalidateCoarseChunksInBox(const FIntVector& MinGrid, const FIntVector& MaxGrid)
{
    if (StreamingMaxLOD <= 0) return;

    // A coarse chunk samples the finer lattice through the halo of the LOD0 chunks it borders,
    // so an edit inside a LOD0 box also invalidates the coarse shells touching that box.
    TArray<FChunkKey> Rebuild;
    for (const auto& Pair : ChunkMeshes)
    {
        const FChunkKey& Key = Pair.Key;
        if (Key.LOD <= 0) continue;

        // Both boxes in LOD0 voxels: L0Origin / L0End convert a chunk key to that space.
        const int32 X0 = VoxelLOD::L0Origin(Key, 0), X1 = VoxelLOD::L0End(Key, 0) - 1;
        const int32 Y0 = VoxelLOD::L0Origin(Key, 1), Y1 = VoxelLOD::L0End(Key, 1) - 1;
        const int32 Z0 = VoxelLOD::L0Origin(Key, 2), Z1 = VoxelLOD::L0End(Key, 2) - 1;

        const bool bOverlap =
            (X0 <= MaxGrid.X + 1 && MinGrid.X - 1 <= X1) &&
            (Y0 <= MaxGrid.Y + 1 && MinGrid.Y - 1 <= Y1) &&
            (Z0 <= MaxGrid.Z + 1 && MinGrid.Z - 1 <= Z1);

        if (bOverlap) Rebuild.Add(Key);
    }

    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.CoarseChunks, Rebuild.Num());

    for (const FChunkKey& Key : Rebuild)
    {
        RequeueChunk(Key);
    }
}

// ============================================================
// StreamTick（自然加载/卸载，异步，走 tick 没问题）
// ============================================================
void UVoxelTerrainComponent::StreamTick_Implementation()
{
    // Focus accounting: see VoxelChunkTiming's FocusTicks comment. A run whose numbers are meant to be
    // compared must not be interrupted by clicking into another window.
    ++VoxelChunkTiming::Counters.FocusTicks;
    if (!FApp::HasFocus())
    {
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.FocusUnfocusedTicks, 1);
    }

    // One-shot trace: proves the streaming ticker is alive (useful when validating from a command line).
    // FirstTickTime is what the "window fully resident" line is measured against, so the load time of a
    // window - the thing a player actually notices - is in the log without a profiler.
    static bool bLoggedFirstTick = false;
    static double FirstTickTime = 0.0;
    static bool bSettledLogged[VoxelLOD::MaxLOD + 1] = { false };
    if (!bLoggedFirstTick)
    {
        bLoggedFirstTick = true;
        FirstTickTime = FPlatformTime::Seconds();
        UE_LOG(LogVoxelTerrain, Display, TEXT("StreamTick: first tick (LOD0 radius %d x %d chunks, MaxLOD=%d, shell=%d, resident chunks=%d)"),
            LOD0RadiusChunksXY, LOD0RadiusChunksZ, StreamingMaxLOD, LODShellChunks, ChunkMeshes.Num());
    }

    UWorld* World = GetWorld();
    if (!World) return;

    APlayerController* PC = World->GetFirstPlayerController();
    if (!PC) return;

    APawn* Pawn = PC->GetPawnOrSpectator();
    if (!Pawn) return;

    // View moves queued by VoxelTerrain.AutoMoveView. Streaming is normally judged on a settled
    // world, which is the easy case: every window has been served and everything past its unload
    // delay is already gone. A camera that keeps moving is where the unload slack and the coverage
    // rule can disagree, and a command line run cannot press keys, so the move is queued here and
    // applied on the game thread before this tick reads the anchor.
    if (PendingViewMoves.Num() > 0)
    {
        const double MoveNow = FPlatformTime::Seconds();
        for (int32 iMove = PendingViewMoves.Num() - 1; iMove >= 0; --iMove)
        {
            if (PendingViewMoves[iMove].DueTime > MoveNow) continue;

            const FVector Offset = PendingViewMoves[iMove].Offset;
            const bool bSweep = PendingViewMoves[iMove].bSweep;
            const bool bKeepInAir = PendingViewMoves[iMove].bKeepInAir;
            PendingViewMoves.RemoveAt(iMove);

            const FVector Before = Pawn->GetActorLocation();

            if (bKeepInAir && IsPositionInsideSolid(Before + Offset))
            {
                const int32 Dropped = PendingViewMoves.Num();
                PendingViewMoves.Reset();
                UE_LOG(LogVoxelTerrain, Display,
                    TEXT("VoxelTerrain.AutoMoveView: the next move of (%.0f, %.0f, %.0f) cm would bury the view target: %s. "
                         "Stopping the sequence (%d queued move(s) dropped) so the run measures a camera that can see terrain; pass keepInAir 0 to dig through the ground anyway."),
                    Offset.X, Offset.Y, Offset.Z,
                    *DescribeVoxelAt(Before + Offset), Dropped);
                break;
            }
            if (bSweep)
            {
                Pawn->AddActorWorldOffset(Offset, true);
            }
            else
            {
                Pawn->SetActorLocation(Before + Offset, false, nullptr, ETeleportType::TeleportPhysics);
            }

            const FVector After = Pawn->GetActorLocation();
            const double Moved = (After - Before).Size();
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("VoxelTerrain.AutoMoveView: view target moved by (%.0f, %.0f, %.0f) cm to (%.0f, %.0f, %.0f). The camera is %s.%s"),
                After.X - Before.X, After.Y - Before.Y, After.Z - Before.Z,
                After.X, After.Y, After.Z,
                *DescribeVoxelAt(After),
                (Moved < 0.5 * Offset.Size())
                    ? TEXT("  [BLOCKED: the move was stopped part way, the run is not measuring a travelling camera]")
                    : TEXT(""));
        }
    }

    const FVector CamLoc = Pawn->GetActorLocation();
    const double Now = FPlatformTime::Seconds();

    const int32 MaxLod = FMath::Clamp(StreamingMaxLOD, 0, VoxelLOD::MaxLOD);

    // ============ Memory governor: what this tick is allowed to ask for ============
    // Two different limits have to be respected and they are not the same thing:
    //   - commit headroom (FPlatformMemoryStats::AvailableVirtual = page file limit minus what every
    //     process has committed). This is the one the OOM in GenericPlatformMemory.cpp dies on, and on
    //     Windows it is exhausted by an editor that is only using a third of its working set, because
    //     committed-but-untouched pages count against it and other processes count against it too.
    //   - physical headroom, which the page file can only postpone.
    // The terrain's own footprint is measured from the arrays it owns, so a machine that is already
    // full from something else shrinks the terrain instead of crashing.
    int64 CommitFreeBytes = 0;
    int64 PhysicalFreeBytes = 0;
    QueryMemoryHeadroom(CommitFreeBytes, PhysicalFreeBytes);

    const FStreamingFootprint Footprint = EstimateStreamingFootprint();
    const FGuardDecision Decision = UpdateStreamingMemoryGuard(Now, MaxLod, Footprint, CommitFreeBytes, PhysicalFreeBytes);

    const int32 EffMaxLod = FMath::Max(0, MaxLod - FMath::Min(GuardCutLevel, MaxLod));
    GuardRadiusCut = FMath::Max(0, GuardCutLevel - MaxLod);
    GuardActiveMaxLOD = EffMaxLod;
    const int32 EffRadiusXY = FMath::Max(1, LOD0RadiusChunksXY - GuardRadiusCut);
    const int32 EffRadiusZ = FMath::Max(1, LOD0RadiusChunksZ - GuardRadiusCut);
    const bool bGuardEngaged = (GuardCutLevel > 0);

    // Over the hard cap, or the terrain is what is standing between the process and its commit limit:
    // stop asking, and let the unload rules below reclaim. Requesting while over budget is what turns a
    // slow machine into a crash. This is the governor's own decision rather than a second reading of the
    // headroom here, so the gate and the cut ladder cannot disagree about whether there is room.
    const bool bStopRequesting = Decision.bBlockRequests;

    // ============ LOD windows (aligned so coverage cannot cut a coarser chunk in half) ============
    // Windows[L] is expressed in LOD-L chunk indices, in absolute chunk indices, built by
    // BuildCoverageWindows: BuildLODWindows from the effective radius and the effective top LOD, re-anchored
    // on the camera, then AlignWindowForCoverage. Building it from the effective values rather than from the
    // properties is what keeps a shrink a configuration the coverage rules understand (trimming an aligned
    // window afterwards can cut a bound in the middle of a coarser chunk, which is the overlap the self-tests
    // report). The AlignPolicy diagnostic calls the same helper, so its numbers are the streaming pass's.
    TArray<VoxelLOD::FLODWindow> Windows =
        BuildCoverageWindows(EffRadiusXY, EffRadiusZ, LODShellChunks, EffMaxLod, CamLoc, CoverageAlignMode);

    // Only the absolute windows belong here: RunVolumeOverlapCheck compares them against chunk keys.
    // They are the effective windows, so every diagnostic answers questions about the region the
    // streaming pass is really building, guard included.
    CachedWindows = Windows;

    // A window switch (AutoStreamRadius, AlignPolicy, a memory guard cut) starts a new load, so the settled
    // trace has to start measuring again: without this reset the "window fully resident" line only ever
    // reports the first window this process served, which is the wrong settle point for everything queued
    // behind a switch (a self-test would measure a world that is still loading).
    static FString SettledWindowSignature;
    const FString WindowSignature = FString::Printf(TEXT("%d x %d shell %d maxlod %d align %d"),
        EffRadiusXY, EffRadiusZ, FMath::Max(1, LODShellChunks), EffMaxLod, CoverageAlignMode);
    if (WindowSignature != SettledWindowSignature)
    {
        SettledWindowSignature = WindowSignature;
        FirstTickTime = Now;
        for (int32 L = 0; L <= VoxelLOD::MaxLOD; ++L) bSettledLogged[L] = false;
    }

    // Periodic streaming diagnostic: what the windows demand versus what is actually resident.
    static double DiagDueTime = 0.0;
    if (Now >= DiagDueTime)
    {
        DiagDueTime = Now + 5.0;

        for (const VoxelLOD::FLODWindow& W : Windows)
        {
            int64 Cells = 0;
            int64 Covered = 0;
            int64 Resident = 0;

            for (int32 X = W.Lo[0]; X < W.Hi[0]; ++X)
            {
                for (int32 Y = W.Lo[1]; Y < W.Hi[1]; ++Y)
                {
                    for (int32 Z = W.Lo[2]; Z < W.Hi[2]; ++Z)
                    {
                        const FChunkKey K(X, Y, Z, W.LOD);
                        ++Cells;
                        if (ChunkMeshes.Contains(K)) ++Resident;
                        else if (VoxelLOD::IsCoveredByFiner(K, Windows)) ++Covered;
                    }
                }
            }

            // The margin is why a window policy is watertight, so print it instead of leaving it to be
            // inferred from a crack list. It is a conservative reading: 0 only says the window of the level
            // below ends at the same plane as this one, which *may* leave a coarse chunk bordering a region
            // that only chunks two levels finer cover. The watertight SelfTest is what decides.
            FString MarginText;
            if (W.LOD > 0)
            {
                const int32 Margin = VoxelLOD::WindowNestingMargin(W, Windows[W.LOD - 1]);
                MarginText = FString::Printf(TEXT(" nesting-margin=%d"), Margin);
                if (Margin <= 0)
                {
                    UE_LOG(LogVoxelTerrain, Warning,
                        TEXT("StreamDiag LOD%d ends at the same plane as the LOD%d window on at least one side "
                            "(shell %d): chunks there can border a region only finer chunks cover."),
                        W.LOD, W.LOD - 1, LODShellChunks);
                }
            }

            UE_LOG(LogVoxelTerrain, Display,
                TEXT("StreamDiag LOD%d: window [%d..%d)x[%d..%d)x[%d..%d) align=%d%s cells=%lld covered-by-finer=%lld need=%lld resident=%lld"),
                W.LOD, W.Lo[0], W.Hi[0], W.Lo[1], W.Hi[1], W.Lo[2], W.Hi[2],
                VoxelLOD::CoverageAlignment(W.LOD, EffMaxLod, CoverageAlignMode),
                *MarginText,
                Cells, Covered, Cells - Covered, Resident);


            // The headline load metric: how long the windows took to be served. Logged once per LOD, so a
            // run that is only there to measure loading does not need a profiler attached.
            if (W.LOD >= 0 && W.LOD <= VoxelLOD::MaxLOD && !bSettledLogged[W.LOD] && Resident >= Cells - Covered)
            {
                bSettledLogged[W.LOD] = true;
                UE_LOG(LogVoxelTerrain, Display,
                    TEXT("StreamDiag LOD%d: window fully resident (%lld chunks) %.1f s after the first streaming tick"),
                    W.LOD, Resident, Now - FirstTickTime);
            }
        }

        if (EffMaxLod < MaxLod || GuardRadiusCut > 0)
        {
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("StreamDiag: configured MaxLOD=%d radius %d x %d x %d, streaming MaxLOD=%d radius %d x %d (memory guard cut level %d)"),
                MaxLod, LOD0RadiusChunksXY, LOD0RadiusChunksXY, LOD0RadiusChunksZ,
                EffMaxLod, EffRadiusXY, EffRadiusZ, GuardCutLevel);
        }

        ReportStreamingMemory();

        // The cost side of the same question: which stage of a chunk, and how much of the game thread
        // the streaming pass and the collision queue take away from each other. The draw volume travels
        // with it so a fps dip reads against the geometry that was on screen at the time.
        const FStreamingFootprint Snap = EstimateStreamingFootprint();
        VoxelChunkTiming::Report(Snap.ResidentChunks, Snap.ChunksWithGeometry, Snap.ResidentTriangles);
    }

    const float SpeedSq = Pawn->GetVelocity().SizeSquared();
    // One tick is 0.16 s. This is the per-window FLOOR of the dispatch, not its ceiling - what actually
    // gets asked for is whatever MaxConcurrentChunkRequests can still hold (see below), scaled with how
    // fast the pawn is moving. Filling the coarse shells matters as much as filling LOD0: a half filled
    // window leaves volumes no resident mesh covers, which is what the overlap check reports as a hole.
    int32 MaxRequestsPerTick = 12;
    if (SpeedSq > 4000000.f)   MaxRequestsPerTick = 24;
    if (SpeedSq > 10000000.f)  MaxRequestsPerTick = 40;

    if (bStopRequesting)
    {
        MaxRequestsPerTick = 0;
        if (!bGuardEngagedLogged)
        {
            bGuardEngagedLogged = true;
            UE_LOG(LogVoxelTerrain, Warning,
                TEXT("Streaming guard: no new chunks requested (resident %d chunks / %.2f GiB, %d in flight, headroom commit %.2f GiB physical %.2f GiB, reserve %d MB, cut level %d). "
                     "The terrain is not loading because the system has no room left for another chunk - see VoxelTerrain.MemoryStats, and the Troubleshooting note on the page file."),
                Footprint.ResidentChunks,
                (double)Footprint.TotalBytes / (1024.0 * 1024.0 * 1024.0),
                Footprint.InFlightChunks,
                (double)CommitFreeBytes / (1024.0 * 1024.0 * 1024.0),
                (double)PhysicalFreeBytes / (1024.0 * 1024.0 * 1024.0),
                MemoryGuardReserveMB, GuardCutLevel);
        }
    }
    else
    {
        bGuardEngagedLogged = false;
    }

    // Every task in flight holds a 300 763-sample voxel grid, the mesh being built on it and shared
    // references to the finer chunks it is matching seams against. That queue is a transient spike on top
    // of the resident set, so it is capped - and the cap is also what a streaming tick asks for, which
    // makes it the valve a cold load's duration is measured against (see MaxConcurrentChunkRequests).
    int32 InFlightBudget = FMath::Max(0, FMath::Max(1, MaxConcurrentChunkRequests) - RequestedChunks.Num());

    // The per-tick budget used to be a fixed count per window, asked for whether the thread pool had
    // finished what it was already given or not. Measured on the shipped windows that is what a cold load
    // pays for: the queue drains between streaming ticks (the memory report reads "in flight 0" while LOD0
    // still needs a thousand chunks), so the pool runs at half its rate and LOD0 - the level the player is
    // standing in - spends 45 s filling a window it can fill in half that time.
    //
    // The queue cap is the limit that actually means something: ask for everything the queue can hold and
    // let the pool feed itself at its own rate. A saturated pool answers this by driving InFlightBudget
    // back to zero, which is the same throttle as before; an idle pool answers it by taking more work.
    auto BaseBudgetFor = [&](int32 L) -> int32
    {
        // A stopped request gate is a gate, not a rebalance: when the memory governor says "no new
        // chunks", no LOD gets any, coarse shells included.
        if (MaxRequestsPerTick <= 0) return 0;
        return (L == 0) ? MaxRequestsPerTick : FMath::Max(8, MaxRequestsPerTick);
    };


    // ============ 加载候选：从最细的窗口往外地扫 ============
    struct FLoadCandidate
    {
        float     DistSq = 0.f;
        int32     Priority = 0;   // 1 = child of a coarser chunk that is already resident or requested
        FChunkKey Key;
    };

    const int64 StreamLoopStartNs = VoxelChunkTiming::NowNs();

    // Coverage census for this tick: demanded window cells with nothing covering them, and the age of the
    // oldest. Reported by StreamDiag as "coverage gaps", because a chunk that will appear in 900 ms is only
    // a defect for as long as it is not there.
    int32 GapChunksThisTick = 0;
    double GapMaxAgeThisTick = 0.0;
    int32 GapCoveredByCoarserThisTick = 0;

    // A cell is "still showing terrain" when some resident chunk at a coarser LOD has a volume that
    // contains it. Windows are aligned so a finer cell normally sits wholly inside one coarser cell; the
    // scan walks the coarser levels outward from this one and stops at the first resident hit.
    auto IsCellCoveredByResidentCoarser = [this](const FChunkKey& Key) -> bool
    {
        const double FineSize = VoxelLOD::ChunkWorldSize(Key.LOD);
        const double WorldMin[3] =
        {
            (double)Key.X * FineSize,
            (double)Key.Y * FineSize,
            (double)Key.Z * FineSize
        };

        for (int32 C = Key.LOD + 1; C <= VoxelLOD::MaxLOD; ++C)
        {
            const double CoarseSize = VoxelLOD::ChunkWorldSize(C);
            const FChunkKey Coarser(
                FMath::FloorToInt(WorldMin[0] / CoarseSize),
                FMath::FloorToInt(WorldMin[1] / CoarseSize),
                FMath::FloorToInt(WorldMin[2] / CoarseSize),
                C);

            if (ChunkMeshes.Contains(Coarser)) return true;
        }
        return false;
    };

    for (int32 L = 0; L < Windows.Num(); ++L)
    {
        const VoxelLOD::FLODWindow& W = Windows[L];
        const double ChunkWorld = VoxelLOD::ChunkWorldSize(L);

        TArray<FLoadCandidate> Candidates;
        Candidates.Reserve(512);

        for (int32 X = W.Lo[0]; X < W.Hi[0]; ++X)
        {
            for (int32 Y = W.Lo[1]; Y < W.Hi[1]; ++Y)
            {
                for (int32 Z = W.Lo[2]; Z < W.Hi[2]; ++Z)
                {
                    const FChunkKey Key(X, Y, Z, L);

                    if (ChunkMeshes.Contains(Key))
                    {
                        ChunkLastActiveTime.FindOrAdd(Key) = Now;
                        continue;
                    }

                    if (RequestedChunks.Contains(Key)) continue;

                    // Rule 1: a coarse chunk only exists where the finer window stops covering it.
                    if (VoxelLOD::IsCoveredByFiner(Key, Windows)) continue;

                    // Coverage census: this window cell is demanded and has nothing drawn in it, which is
                    // the hole a player sees. Timed from the first tick it was noticed missing, so a chunk
                    // that queued behind the budget is charged for the queue too.
                    NoteChunkGeometryAbsent(Key, Now, false);
                    if (const double* GapSince = ChunkGeometryAbsentSince.Find(Key))
                    {
                        const double GapAge = Now - *GapSince;
                        ++GapChunksThisTick;
                        if (GapAge > GapMaxAgeThisTick) GapMaxAgeThisTick = GapAge;

                        // Nothing is drawn *at this cell's own LOD* - but is anything drawn there at all? A
                        // resident coarser chunk whose volume contains this cell still shows terrain, which
                        // is the difference between a hole in the world and a region waiting to be refined.
                        if (IsCellCoveredByResidentCoarser(Key))
                        {
                            ++GapCoveredByCoarserThisTick;
                        }
                    }

                    const FVector Center(
                        (float)((Key.X + 0.5) * ChunkWorld),
                        (float)((Key.Y + 0.5) * ChunkWorld),
                        (float)((Key.Z + 0.5) * ChunkWorld));

                    // A finer chunk inside a volume a coarser chunk still meshes is the only way that
                    // coarse chunk can be released (the unload rule waits for every child to exist), so
                    // those requests go first. Otherwise both meshes cover the same volume until the
                    // window happens to be filled by distance order, which is what the overlap check
                    // reports.
                    int32 Priority = 0;
                    if (L + 1 < Windows.Num())
                    {
                        const FChunkKey Parent(
                            VoxelLOD::FloorDiv(X, 2),
                            VoxelLOD::FloorDiv(Y, 2),
                            VoxelLOD::FloorDiv(Z, 2),
                            L + 1);
                        if (ChunkMeshes.Contains(Parent) || RequestedChunks.Contains(Parent)) Priority = 1;
                    }

                    Candidates.Add({ (float)FVector::DistSquared(Center, CamLoc), Priority, Key });
                }
            }
        }

        if (Candidates.Num() == 0) continue;

        Candidates.Sort([](const FLoadCandidate& A, const FLoadCandidate& B)
            {
                if (A.Priority != B.Priority) return A.Priority > B.Priority;
                return A.DistSq < B.DistSq;
            });

        // Coarse shells keep a reservation out of the queue - the minimum they were always guaranteed - so
        // LOD0 cannot eat the whole in-flight window and leave the distant rings empty. It is a floor for
        // them, not a cap: a shell with nothing buildable this tick (its finer neighbours are still being
        // generated) leaves its share in the queue for the windows that are.
        int32 CoarseReservation = 0;
        for (int32 M = L + 1; M < Windows.Num(); ++M) CoarseReservation += BaseBudgetFor(M);

        const int32 BaseBudget = BaseBudgetFor(L);
        // Written as an either/or rather than a max() so the memory governor cannot be routed around:
        // bStopRequesting sets MaxRequestsPerTick to 0, and a queue-headroom term on its own would
        // happily fill that queue. When the guard is on, nothing is requested at any LOD.
        const int32 Budget = (MaxRequestsPerTick <= 0)
            ? 0
            : FMath::Max(BaseBudget, InFlightBudget - CoarseReservation);
        int32 Count = FMath::Min(Candidates.Num(), Budget);
        if (Count > InFlightBudget) Count = InFlightBudget;

        for (int32 i = 0; i < Count; ++i)
        {
            const FChunkKey& Key = Candidates[i].Key;

            TSharedPtr<FChunkMeshJob> Job;
            if (Key.LOD > 0)
            {
                Job = MakeShared<FChunkMeshJob>();
                if (!BuildChunkMeshJob(Key, *Job))
                {
                    continue;   // finer neighbour still in flight, retry next tick
                }
            }

            RequestedChunks.Add(Key);
            --InFlightBudget;
            const int32 CurrentVersion = ChunkVersions.FindOrAdd(Key);
            SpawnChunkAsyncTask(Key, CurrentVersion, Job);
        }
    }

    VoxelChunkTiming::Add(VoxelChunkTiming::Counters.StreamLoopNs,
        VoxelChunkTiming::NowNs() - StreamLoopStartNs);
    ++VoxelChunkTiming::Counters.StreamTicks;

    VoxelChunkTiming::Counters.GapOpenChunks   = GapChunksThisTick;
    VoxelChunkTiming::Counters.GapOpenMaxAgeNs = (int64)(GapMaxAgeThisTick * 1e9);
    VoxelChunkTiming::Counters.GapOpenCovered  = GapCoveredByCoarserThisTick;

    // ============ 卸载：掉出自己那一级的窗口（放宽一格）超过 UnloadDelay 才回收 ============
    const int64 UnloadT0 = VoxelChunkTiming::NowNs();
    LocalBounds = FBox(ForceInit);

    // A coarse chunk that the finer window now covers completely is redundant. It still has to
    // stay until the finer chunks around it are actually there, otherwise we would punch a hole.
    auto FinerChunksPresent = [&](const FChunkKey& Key) -> bool
    {
        if (Key.LOD <= 0) return false;

        for (int32 dx = 0; dx < 2; ++dx)
        {
            for (int32 dy = 0; dy < 2; ++dy)
            {
                for (int32 dz = 0; dz < 2; ++dz)
                {
                    const FChunkKey Fine(Key.X * 2 + dx, Key.Y * 2 + dy, Key.Z * 2 + dz, Key.LOD - 1);
                    if (!ChunkMeshes.Contains(Fine) && !RequestedChunks.Contains(Fine)) return false;
                }
            }
        }
        return true;
    };

    TArray<FChunkKey> ToUnload;
    for (auto& Pair : ChunkMeshes)
    {
        const FChunkKey& Key = Pair.Key;

        // The governor dropped this LOD shell (or trimmed this cell out of every window): the streaming
        // pass is not building it any more, so it goes now rather than after UnloadDelay - reclaiming it
        // is the whole point of the cut. Chunks the guard reclaims are outside what is being streamed,
        // which is the same region the ordinary unload rule would eventually reclaim; only the grace
        // period is skipped.
        if (Key.LOD > EffMaxLod)
        {
            ToUnload.Add(Key);
            continue;
        }

        const int32 L = FMath::Clamp(Key.LOD, 0, Windows.Num() - 1);
        const VoxelLOD::FLODWindow& W = Windows[L];

        bool bInsideWindow = true;
        bool bStrictlyInside = true;
        for (int32 a = 0; a < 3; ++a)
        {
            const int32 Idx = VoxelLOD::AxisIndex(Key, a);
            // Tested before the slack test below, which may break out of the loop: a chunk that is outside
            // the window at all is never "strictly inside" it.
            if (Idx < W.Lo[a] || Idx >= W.Hi[a]) bStrictlyInside = false;
            if (Idx < W.Lo[a] - 1 || Idx >= W.Hi[a] + 1) { bInsideWindow = false; break; }
        }

        // The one chunk of unload slack is a thrash guard. A chunk kept only by that slack can be a child of
        // a coarser chunk whose own window still wants it - the two meshes then cover the same volume, and the
        // parent is only released once every child exists, so slack is not allowed to survive a resident
        // parent. Slack that has no resident parent only lasts UnloadDelay (see the idle timer below).
        //
        // This applies at LOD0 as well: after the view moves, the row of LOD0 chunks left over in the one
        // chunk of slack keeps meshing ground that its LOD1 parent already covers (the overlap check counts
        // it as a partial overlap), and because a window only ever requests cells strictly inside itself,
        // the neighbours that row would need to stay continuous are never requested - so the same stub is
        // also where the watertight check finds its cracks. Dropping a slack-only child is safe: the parent
        // covers its volume, and coverage alignment means a transitioned face group can never contain such
        // a child (a group spans indices {2k, 2k+1} while a slack cell sits at Lo-1 or Hi, which are odd),
        // so no seam loses half its backing. RebuildChunksWithChangedTransitionMask re-meshes any parent
        // whose mask changes as a result.
        bool bInsideResidentParent = false;
        if (!bStrictlyInside && Key.LOD + 1 < Windows.Num())
        {
            const FChunkKey Parent(
                VoxelLOD::FloorDiv(Key.X, 2),
                VoxelLOD::FloorDiv(Key.Y, 2),
                VoxelLOD::FloorDiv(Key.Z, 2),
                Key.LOD + 1);
            bInsideResidentParent = ChunkMeshes.Contains(Parent);
        }

        // Rule 1 on the way out as well: keeping a covered coarse chunk meshes the same volume
        // twice, which is what the watertight check reports as an overlap.
        if (VoxelLOD::IsCoveredByFiner(Key, Windows) && FinerChunksPresent(Key))
        {
            ToUnload.Add(Key);
            continue;
        }

        // Strictly inside its own window: keep unconditionally. Kept only by the one chunk of slack: keep it
        // while it was actually needed recently, otherwise reclaim it. A slack shell that never expires is a
        // permanent ring of meshed ground outside every window; at the outermost LOD there is no coarser
        // parent to take the volume over, so such a ring survives every tick forever, which both wastes
        // triangles and stops the outer skin of the resident set from being a box - the watertight check then
        // counts the open faces at the edge of the streamed region as cracks, because they are no longer on
        // the skin of the set it is looking at.
        if (bInsideWindow && bStrictlyInside && !bInsideResidentParent)
        {
            if (Pair.Value.IsValid() && Pair.Value->Bounds.IsValid) LocalBounds += Pair.Value->Bounds;
            continue;
        }

        // Anything else - slack-only, or already beyond the slack - is decided by the idle timer, so a window
        // that jitters back over the chunk does not pay for a second generation. Not while the guard is
        // engaged: thrash protection is a performance rule, and the guard exists because memory is out.
        if (bGuardEngaged)
        {
            ToUnload.Add(Key);
            continue;
        }

        if (const double* LastTime = ChunkLastActiveTime.Find(Key))
        {
            if (Now - *LastTime < UnloadDelay)
            {
                if (Pair.Value.IsValid() && Pair.Value->Bounds.IsValid) LocalBounds += Pair.Value->Bounds;
                continue;
            }
        }

        ToUnload.Add(Key);
    }

    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.UnloadNs,
        VoxelChunkTiming::NowNs() - UnloadT0);
    if (ToUnload.Num() > 0)
    {
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.UnloadChunks, ToUnload.Num());
    }

    for (const FChunkKey& Key : ToUnload)
    {
        ChunkMeshes.Remove(Key);
        ChunkVoxelData.Remove(Key);   // ⭐ 清理体素缓存
        ChunkLastActiveTime.Remove(Key);
        ChunkTransitionMasks.Remove(Key);
        RequestedChunks.Remove(Key);
        ChunkVersions.Remove(Key);

        // No gap is recorded for a chunk streaming no longer wants, and its census entry must not survive
        // it: the key can come back later as a fresh demand.
        RemeshingChunks.Remove(Key);
        ChunkGeometryAbsentSince.Remove(Key);
        ChunkGeometryTornDown.Remove(Key);

        RemoveCollisionForChunk(Key);

        FVoxelSceneProxy* Proxy = static_cast<FVoxelSceneProxy*>(SceneProxy);
        if (Proxy)
        {
            ENQUEUE_RENDER_COMMAND(RemoveVoxelChunk)(
                [Proxy, Key](FRHICommandListImmediate& RHICmdList)
                {
                    Proxy->RemoveChunk_RenderThread(RHICmdList, Key);
                });
        }
    }

    if (BenchSpreadLeft > 0 && Now >= BenchSpreadDueTime)
    {
        if (BenchSpreadStartSeconds <= 0.0)
        {
            BenchSpreadStartSeconds = Now;
            VoxelChunkTiming::ResetEditCounters();
            FTransvoxelMesher::ResetPartialTimings();
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("BenchEdit spread: editing now, %d pair(s) left, one pair per streaming tick (%.2f s apart, the rate a held mouse button edits at). Read the cost in the StreamDiag fps windows."),
                BenchSpreadLeft, 0.16);
        }

        // A fresh spot per pair, same as the burst benchmark, so every pair really changes the density.
        const int32 i = BenchSpreadIndex++;
        const FVector Spot = BenchSpreadCentre + FVector((float)(i % 4) * 600.0f, (float)(i / 4) * 600.0f, 0.0f);
        ApplyEdit(Spot, BenchSpreadRadius, false);
        ApplyEdit(Spot, BenchSpreadRadius, true);
        --BenchSpreadLeft;

        if (BenchSpreadLeft == 0)
        {
            const double SpreadMs = (Now - BenchSpreadStartSeconds) * 1000.0;
            const int32 Pairs = i + 1;
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("BenchEdit spread finished: %d pair(s) over %.1f s of real time (%.1f ms of wall clock per pair); collision re-cooked between the ticks, %d chunk(s) still waiting."),
                Pairs, SpreadMs / 1000.0, SpreadMs / (double)Pairs, DirtyCollisionChunks.Num());
            VoxelChunkTiming::ReportEdits();
            BenchSpreadStartSeconds = 0.0;
        }
    }

    if (BenchEditIterations > 0 && Now >= BenchEditDueTime)
    {
        const float BenchRadius = BenchEditRadius;
        const int32 BenchSteps = BenchEditIterations;
        BenchEditIterations = 0;
        BenchEditDueTime = -1.0;
        RunBenchEdit(BenchRadius, BenchSteps);
    }

    // A scheduled window switch, so two configurations can be compared inside one session.
    if (StreamRadiusDueTime >= 0.0 && Now >= StreamRadiusDueTime)
    {
        StreamRadiusDueTime = -1.0;
        const int32 OldXY = LOD0RadiusChunksXY, OldZ = LOD0RadiusChunksZ, OldShell = LODShellChunks;
        const int32 OldMaxLod = StreamingMaxLOD;
        LOD0RadiusChunksXY = PendingRadiusXY;
        LOD0RadiusChunksZ = PendingRadiusZ;
        LODShellChunks = PendingShell;
        if (PendingMaxLod >= 0) StreamingMaxLOD = PendingMaxLod;
        PendingMaxLod = -1;
        UE_LOG(LogVoxelTerrain, Display,
            TEXT("AutoStreamRadius: window is now LOD0 %d x %d chunks, shell %d, max LOD %d (was %d x %d, shell %d, max LOD %d). "
                 "Read the next StreamDiag fps and Terrain draw volume lines for the new configuration."),
            LOD0RadiusChunksXY, LOD0RadiusChunksZ, LODShellChunks, StreamingMaxLOD,
            OldXY, OldZ, OldShell, OldMaxLod);
    }

    // A scheduled alignment-policy switch (VoxelTerrain.AlignPolicy with a delay): the same A/B argument as
    // the window switch, only cheaper - the radii, the camera path and the resident set are identical on both
    // sides, and what differs is how far the fine windows were rounded.
    if (AlignPolicyDueTime >= 0.0 && Now >= AlignPolicyDueTime)
    {
        AlignPolicyDueTime = -1.0;
        const int32 OldMode = CoverageAlignMode;
        CoverageAlignMode = (PendingAlignMode != 0) ? 1 : 0;
        PendingAlignMode = -1;
        UE_LOG(LogVoxelTerrain, Display,
            TEXT("AlignPolicy: coverage alignment is now mode %d (%s), was mode %d (%s). "
                 "Read the next StreamDiag LOD lines for the window bounds and the churn line for what it cost."),
            CoverageAlignMode,
            CoverageAlignMode == 0 ? TEXT("two chunks per level") : TEXT("2^(MaxLOD-LOD)"),
            OldMode,
            OldMode == 0 ? TEXT("two chunks per level") : TEXT("2^(MaxLOD-LOD)"));
    }

    // The scheduled tests only report seconds after the command line that queued them, and nothing
    // else closes a -game run: without this a scripted regression has to kill the process. Going
    // through the engine's own Quit command is what makes the shutdown orderly - the render threads
    // are joined and the log is flushed instead of the process simply disappearing.
    if (QuitDueTime >= 0.0 && Now >= QuitDueTime)
    {
        QuitDueTime = -1.0;
        UE_LOG(LogVoxelTerrain, Display, TEXT("AutoQuit: ending the session, %d resident chunks"),
            ChunkMeshes.Num());
        if (GEngine) GEngine->Exec(GetWorld(), TEXT("Quit"));
    }

    // A whole-set re-mesh, on a timer, so the mesh stage can be measured against itself: the resident
    // chunk set is the same for every queued re-mesh in this session, which is what makes the StreamDiag
    // cost line a comparison of mesher settings rather than a comparison of two streaming histories.
    while (QueuedRebuilds.Num() > 0 && Now >= QueuedRebuilds[0].DueTime)
    {
        const FQueuedChunkRebuild Job = QueuedRebuilds[0];
        QueuedRebuilds.RemoveAt(0);

        // Switched through the console variables themselves, the same way an operator would type them,
        // so a scheduled A/B cannot drift away from what the mesher actually reads.
        if (Job.NormalSource >= 0 && GEngine)
        {
            GEngine->Exec(GetWorld(), *FString::Printf(TEXT("VoxelTerrain.NormalSource %d"), Job.NormalSource));
        }
        if (Job.WeldMethod >= 0 && GEngine)
        {
            GEngine->Exec(GetWorld(), *FString::Printf(TEXT("VoxelTerrain.NormalWeld %d"), Job.WeldMethod));
        }

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("AutoRebuildChunks: re-meshing %d resident chunk mesh(es), normal source %d weld method %d"),
            ChunkMeshes.Num(), (int32)FTransvoxelMesher::GetNormalSource(),
            (int32)FTransvoxelMesher::GetNormalWeldMethod());
        RebuildResidentChunks();
    }

    // The follow-up passes a rebuild scheduled for itself (see ContinueResidentRebuild).
    if (RebuildRetryDueTime >= 0.0 && Now >= RebuildRetryDueTime)
    {
        RebuildRetryDueTime = -1.0;
        ContinueResidentRebuild();
    }

    if (bAutoSelfTest && AutoSelfTestRunsLeft > 0 && Now >= SelfTestDueTime)
    {
        UE_LOG(LogVoxelTerrain, Display, TEXT("SelfTest: auto run, %d left, resident chunks=%d"),
            AutoSelfTestRunsLeft, ChunkMeshes.Num());
        RunVolumeOverlapCheck();
        for (int32 L = 0; L <= SelfTestMaxLOD; ++L)
        {
            RunWatertightCheck(L, SelfTestDetail);
        }
        --AutoSelfTestRunsLeft;
        SelfTestDueTime = Now + 6.0;

        // Queued patch dumps run once, after the last self-test pass, so they see the same settled
        // chunk set the watertight report was measured on.
        if (AutoSelfTestRunsLeft <= 0 && (PendingDumps.Num() > 0 || bPendingNormalCheck || bPendingSeamCheck))
        {
            for (const FDumpRequest& Request : PendingDumps)
            {
                if (Request.bCells)
                {
                    DumpChunkCells(Request.Key, Request.X0, Request.X1, Request.Y0, Request.Y1,
                        Request.Z0, Request.Z1);
                }
                else
                {
                    DumpTransitionPatch(Request.Key, Request.Face, Request.U0, Request.U1,
                        Request.V0, Request.V1);
                }
            }
            PendingDumps.Reset();

            if (bPendingNormalCheck)
            {
                bPendingNormalCheck = false;
                RunNormalCheck(PendingNormalCheckLod, PendingNormalCheckDetail);
            }

            // After the normal check on purpose: the two report on the same settled chunk set, and
            // the seam numbers only mean something next to the per-mesh ones.
            if (bPendingSeamCheck)
            {
                bPendingSeamCheck = false;
                RunSeamCheck(PendingSeamCheckLod, PendingSeamCheckDetail);
            }
        }
    }

    // A finer neighbour appearing or disappearing changes a coarse chunk's transition mask; the
    // chunk has to be re-meshed, otherwise the slab and the regular cells disagree.
    // Timed: this walks every resident chunk on the game thread, every tick, and an edit in an LOD0
    // chunk changes the mask of the coarse shells around it.
    const int64 MaskT0 = VoxelChunkTiming::NowNs();
    const int32 MaskRequeued = RebuildChunksWithChangedTransitionMask();
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.MaskNs,
        VoxelChunkTiming::NowNs() - MaskT0);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.MaskScanNs,
        VoxelChunkTiming::NowNs() - MaskT0);
    if (MaskRequeued > 0)
    {
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.MaskChunks, MaskRequeued);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.MaskRequeues, MaskRequeued);
    }
}

// ============================================================
// OnChunkGenerated（自然加载的回调，编辑不走这里）
// ============================================================
void UVoxelTerrainComponent::OnChunkGenerated(
    FChunkKey Key,
    TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh,
    TSharedPtr<FVoxelChunkData> VoxelData,
    int32 Version)
{
    // Game-thread half of a chunk: storing the voxel cache and mesh, growing LocalBounds and handing the
    // mesh to the render thread. Measured separately from the worker because it runs in the same ticker
    // budget as the request dispatch.
    VoxelChunkTiming::FScopedAccumulate AcceptTimer(VoxelChunkTiming::Counters.AcceptNs);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.AcceptCalls, 1);

    // Was this chunk still wanted at the moment the result landed? Asked before RequestedChunks.Remove,
    // because asking after it would answer "no" for every chunk and drop every result.
    const bool bStillWanted = RequestedChunks.Contains(Key);

    RequestedChunks.Remove(Key);

    // Was this an in-place re-mesh? Read before the early returns below, because every one of them ends the
    // re-mesh too: a chunk left in RemeshingChunks would keep its finer consumers deferring forever.
    const bool bWasRemeshInPlace = RemeshingChunks.Remove(Key) != 0;

    if (!Mesh.IsValid()) return;

    // 版本不匹配 → 丢弃（编辑期间版本号会变，让编辑的同步结果胜出）
    if (Version != ChunkVersions.FindRef(Key)) return;

    // The chunk stopped being wanted while its task was running: it was unloaded out from under the task
    // (the camera moved on, an edit invalidated it, or the memory guard reclaimed its shell). Accepting the
    // result would put back exactly what streaming just decided to drop - a voxel cache, a mesh and a render
    // resource for a chunk outside the window - and the resident set could then never shrink, because the
    // unload rule and the generation queue would chase each other forever.
    if (!bStillWanted)
    {
        // The whole chunk - voxel cache, mesh, seam work - was generated for a window that no longer
        // wants it. Counted, because a movement that re-anchors the windows pays for this repeatedly.
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.WastedChunks, 1);
        UE_LOG(LogVoxelTerrain, Verbose,
            TEXT("OnChunkGenerated: dropped the result for chunk (%d, %d, %d) LOD %d, it is no longer requested (unloaded or reclaimed while it was being generated)."),
            Key.X, Key.Y, Key.Z, Key.LOD);
        return;
    }

    ChunkMeshes.Add(Key, Mesh);

    // The coverage census ends here. A chunk that was replaced in place had its old mesh on screen the
    // whole time, so it is not a gap and is not timed; a chunk that had been torn down for a re-mesh, or
    // that had never existed, is timed from the moment it was first noticed missing.
    if (bWasRemeshInPlace)
    {
        ChunkGeometryAbsentSince.Remove(Key);
        ChunkGeometryTornDown.Remove(Key);

        // Is the lattice this chunk now samples with the same one a coarser neighbour was meshed against?
        // An in-place re-mesh keeps the chunk resident, so the CoarseNeighbour mask of every chunk one level
        // above it is unchanged and none of them is re-meshed by it. That is only safe while regenerating this
        // chunk's voxel lattice reproduces it exactly; if it does not, every band above this chunk is now
        // meshing against samples that no longer exist, and the seam opens without any mask ever changing.
        if (VoxelData.IsValid())
        {
            if (const TSharedPtr<FVoxelChunkData>* Old = ChunkVoxelData.Find(Key))
            {
                if (Old->IsValid())
                {
                    int64 Differ = 0, Total = 0, FirstAt = -1;
                    FVoxelWeight OldW = 0, NewW = 0;
                    for (int32 x = -1; x <= VoxelConfig::ChunkSize; ++x)
                    {
                        for (int32 y = -1; y <= VoxelConfig::ChunkSize; ++y)
                        {
                            for (int32 z = -1; z <= VoxelConfig::ChunkSize; ++z)
                            {
                                const FVoxel& A = (*Old)->At(x, y, z);
                                const FVoxel& B = VoxelData->At(x, y, z);
                                ++Total;
                                if (A.Weight != B.Weight)
                                {
                                    if (Differ == 0)
                                    {
                                        FirstAt = (int64)(((x + 1) * VoxelConfig::PaddedStride) + (y + 1)) * VoxelConfig::PaddedStride + (z + 1);
                                        OldW = A.Weight;
                                        NewW = B.Weight;
                                    }
                                    ++Differ;
                                }
                            }
                        }
                    }

                    int32 Consumers = 0;
                    for (int32 Face = 0; Face < 6; ++Face)
                    {
                        FChunkKey Coarser;
                        if (VoxelLOD::CoarseNeighbour(Key, Face, Coarser) && ChunkMeshes.Contains(Coarser))
                        {
                            ++Consumers;
                        }
                    }

                    if (Differ > 0)
                    {
                        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshLatticeChanged, 1);
                        UE_LOG(LogVoxelTerrain, Warning,
                            TEXT("RemeshInPlace: chunk (%d, %d, %d) LOD %d regenerated its voxel lattice and %lld of %lld samples differ (first at flat index %lld: %d -> %d); %d resident coarser chunk(s) are meshed against the old one and no mask changed for them."),
                            Key.X, Key.Y, Key.Z, Key.LOD, Differ, Total, FirstAt, (int32)OldW, (int32)NewW, Consumers);
                    }
                    else
                    {
                        UE_LOG(LogVoxelTerrain, Verbose,
                            TEXT("RemeshInPlace: chunk (%d, %d, %d) LOD %d regenerated its voxel lattice bitwise identical (%lld samples), %d resident coarser chunk(s) above it."),
                            Key.X, Key.Y, Key.Z, Key.LOD, Total, Consumers);
                    }
                }
            }
        }

        // Its collision was kept as it was, so it has to be re-cooked from the new mesh. LOD0 only:
        // collision is an LOD0 concept in this plugin (see ProcessCollisionQueue).
        if (Key.LOD <= 0 && ChunkCollisionProxies.Contains(Key))
        {
            MarkCollisionDirty(Key);
        }
    }
    else
    {
        NoteChunkGeometryArrived(Key, FPlatformTime::Seconds(), ChunkGeometryTornDown.Contains(Key) != 0);
    }

    // ⭐ 缓存体素数据（供 ApplyEdit 读原始密度）
    if (VoxelData.IsValid())
    {
        ChunkVoxelData.Add(Key, VoxelData);
    }

    ChunkLastActiveTime.Add(Key, FPlatformTime::Seconds());

    if (Mesh->Bounds.IsValid)
    {
        if (LocalBounds.IsValid)
            LocalBounds += Mesh->Bounds;
        else
            LocalBounds = Mesh->Bounds;
    }
    //bBoundsDirty = true;

    FVoxelSceneProxy* Proxy = static_cast<FVoxelSceneProxy*>(SceneProxy);
    if (Proxy)
    {
        ENQUEUE_RENDER_COMMAND(AddVoxelChunk)(
            [Proxy, Key, Mesh](FRHICommandListImmediate& RHICmdList)
            {
                Proxy->AddChunk_RenderThread(RHICmdList, Key, Mesh);
            });
    }
  /*  else
    {
        PendingPushToSceneProxy.Add(Key);
    }*/

    // DispatchVegetationTask(Key, Mesh);  // 渲染植物线程

}

//void UVoxelTerrainComponent::FlushPendingPushToSceneProxy()
//{
//    if (PendingPushToSceneProxy.Num() == 0) return;
//
//    FVoxelSceneProxy* Proxy = static_cast<FVoxelSceneProxy*>(SceneProxy);
//    if (!Proxy) return;
//
//    for (const FChunkKey& Key : PendingPushToSceneProxy)
//    {
//        if (auto* MeshPtr = ChunkMeshes.Find(Key))
//        {
//            TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh = *MeshPtr;
//            ENQUEUE_RENDER_COMMAND(AddVoxelChunk)(
//                [Proxy, Key, Mesh](FRHICommandListImmediate& RHICmdList)
//                {
//                    Proxy->AddChunk_RenderThread(RHICmdList, Key, Mesh);
//                });
//        }
//    }
//    PendingPushToSceneProxy.Empty();
//}


// ============================================================
// ApplyEdit
//   ⭐ 优化点：
//     1. NeighborData[27] 缓存 + LastChunkCoord 去重（省 32000 次 TMap::Find）
//     2. 主 chunk 未加载 → continue（删掉 SampleDensity 兜底）
//     3. halo 边界修正（LocalX <= 1 和 LocalX >= ChunkN-1 都算边缘）
//     4. MainMods 按 ChunkCoord 缓存
// ============================================================

void UVoxelTerrainComponent::ApplyEdit(const FVector& WorldPos, float Radius, bool bIsAdd)
{
    constexpr int32 ChunkN = VoxelConfig::ChunkSize;
    constexpr int32 MaxHalo = ChunkN + 1;

    // Phase marks for EditDiag. Sequential marks partition the call, so the sum of the phases is the
    // call and no phase can be silently missing from the report.
    const int64 EditT0 = VoxelChunkTiming::NowNs();
    int64 EditPhaseT = EditT0;
    int32 LocalVoxelWrites = 0;
    auto EditPhase = [&](volatile int64& Counter)
    {
        const int64 Ns = VoxelChunkTiming::NowNs();
        FPlatformAtomics::InterlockedAdd(&Counter, Ns - EditPhaseT);
        EditPhaseT = Ns;
    };

    const float VoxelSize = VoxelConfig::VoxelSize;
    const float Scale = VoxelSize * 1.5f;
    const float InvScale = 1.0f / Scale;
    const float SearchRadius = Radius + Scale;
    const float SearchRadiusSq = SearchRadius * SearchRadius;

    const float WorldX = WorldPos.X, WorldY = WorldPos.Y, WorldZ = WorldPos.Z;
    const FVector GridPos = WorldPos / VoxelSize;
    const int32 RadiusInVoxels = FMath::CeilToInt(SearchRadius / VoxelSize);

    const FIntVector MinGrid(
        FMath::FloorToInt(GridPos.X - RadiusInVoxels - 1),
        FMath::FloorToInt(GridPos.Y - RadiusInVoxels - 1),
        FMath::FloorToInt(GridPos.Z - RadiusInVoxels - 1));
    const FIntVector MaxGrid(
        FMath::FloorToInt(GridPos.X + RadiusInVoxels + 1),
        FMath::FloorToInt(GridPos.Y + RadiusInVoxels + 1),
        FMath::FloorToInt(GridPos.Z + RadiusInVoxels + 1));

    TSet<FChunkKey> TouchedChunks;
    TouchedChunks.Reserve(16);

    const auto FloorDiv = [](int32 V, int32 D) -> int32
        {
            const int32 Q = V / D, R = V % D;
            return Q - ((R != 0 && R < 0) ? 1 : 0);
        };

    // ═════════════ Phase 1：按 Chunk 遍历编辑 ═════════════
    const int32 MinCX = FloorDiv(MinGrid.X, ChunkN);
    const int32 MaxCX = FloorDiv(MaxGrid.X, ChunkN);
    const int32 MinCY = FloorDiv(MinGrid.Y, ChunkN);
    const int32 MaxCY = FloorDiv(MaxGrid.Y, ChunkN);
    const int32 MinCZ = FloorDiv(MinGrid.Z, ChunkN);
    const int32 MaxCZ = FloorDiv(MaxGrid.Z, ChunkN);

    for (int32 cx = MinCX; cx <= MaxCX; ++cx)
    {
        for (int32 cy = MinCY; cy <= MaxCY; ++cy)
        {
            for (int32 cz = MinCZ; cz <= MaxCZ; ++cz)
            {
                const FChunkKey MainKey(cx, cy, cz, 0);
                FVoxelChunkData* MainChunk = nullptr;
                if (auto* P = ChunkVoxelData.Find(MainKey))
                {
                    if (P->IsValid()) MainChunk = P->Get();
                }
                if (!MainChunk) continue;

                FVoxelChunkData* NeighborData[27] = {};
                int32 Idx = 0;
                for (int32 cdx = -1; cdx <= 1; ++cdx)
                    for (int32 cdy = -1; cdy <= 1; ++cdy)
                        for (int32 cdz = -1; cdz <= 1; ++cdz)
                        {
                            const FChunkKey NK(cx + cdx, cy + cdy, cz + cdz, 0);
                            if (auto* N = ChunkVoxelData.Find(NK))
                                if (N->IsValid()) NeighborData[Idx] = N->Get();
                            ++Idx;
                        }

                const int32 KVX = cx * ChunkN;
                const int32 KVY = cy * ChunkN;
                const int32 KVZ = cz * ChunkN;

                const int32 VMinX = (MinGrid.X > KVX) ? MinGrid.X : KVX;
                const int32 VMaxX = (MaxGrid.X < KVX + ChunkN - 1) ? MaxGrid.X : (KVX + ChunkN - 1);
                const int32 VMinY = (MinGrid.Y > KVY) ? MinGrid.Y : KVY;
                const int32 VMaxY = (MaxGrid.Y < KVY + ChunkN - 1) ? MaxGrid.Y : (KVY + ChunkN - 1);
                const int32 VMinZ = (MinGrid.Z > KVZ) ? MinGrid.Z : KVZ;
                const int32 VMaxZ = (MaxGrid.Z < KVZ + ChunkN - 1) ? MaxGrid.Z : (KVZ + ChunkN - 1);

                bool bChunkDirty = false;
                bool bNeedNegX = false, bNeedPosX = false;
                bool bNeedNegY = false, bNeedPosY = false;
                bool bNeedNegZ = false, bNeedPosZ = false;

                // ⭐ 浮点乘法改为增量步进，大幅减少指令数
                float DX = VMinX * VoxelSize - WorldX;
                for (int32 x = VMinX; x <= VMaxX; ++x, DX += VoxelSize)
                {
                    const float DX2 = DX * DX;

                    float DY = VMinY * VoxelSize - WorldY;
                    for (int32 y = VMinY; y <= VMaxY; ++y, DY += VoxelSize)
                    {
                        const float DXY2 = DX2 + DY * DY;
                        if (DXY2 > SearchRadiusSq) continue;

                        float DZ = VMinZ * VoxelSize - WorldZ;
                        for (int32 z = VMinZ; z <= VMaxZ; ++z, DZ += VoxelSize)
                        {
                            const float DistSq = DXY2 + DZ * DZ;
                            if (DistSq > SearchRadiusSq) continue;

                            // ⭐ 干掉 FMath 函数调用
                            const float Dist = sqrtf(DistSq);
                            const float SDF = bIsAdd ? (Dist - Radius) : (Radius - Dist);
                            float W = SDF * InvScale;
                            if (W < -1.0f) W = -1.0f; else if (W > 1.0f) W = 1.0f;
                            const int8 SDFWeight = (int8)(W * 127.0f + (W >= 0.0f ? 0.5f : -0.5f));

                            const int32 LX0 = x - KVX;
                            const int32 LY0 = y - KVY;
                            const int32 LZ0 = z - KVZ;

                            const int8 CurrentWeight = MainChunk->At(LX0, LY0, LZ0).Weight;

                            // ⭐ 干掉 FMath::Min/Max<int8>
                            const int8 FinalWeight = bIsAdd
                                ? (CurrentWeight < SDFWeight ? CurrentWeight : SDFWeight)
                                : (CurrentWeight > SDFWeight ? CurrentWeight : SDFWeight);

                            bChunkDirty = true;
                            ++LocalVoxelWrites;

                            const bool bNegX = (LX0 <= 1);
                            const bool bPosX = (LX0 >= ChunkN - 2);
                            const bool bNegY = (LY0 <= 1);
                            const bool bPosY = (LY0 >= ChunkN - 2);
                            const bool bNegZ = (LZ0 <= 1);
                            const bool bPosZ = (LZ0 >= ChunkN - 2);

                            if (bNegX) bNeedNegX = true;
                            if (bPosX) bNeedPosX = true;
                            if (bNegY) bNeedNegY = true;
                            if (bPosY) bNeedPosY = true;
                            if (bNegZ) bNeedNegZ = true;
                            if (bPosZ) bNeedPosZ = true;

                            int32 XOffsets[2] = { 0, 0 };
                            int32 YOffsets[2] = { 0, 0 };
                            int32 ZOffsets[2] = { 0, 0 };
                            int32 NX = 1, NY = 1, NZ = 1;
                            if (bNegX) XOffsets[NX++] = -1; else if (bPosX) XOffsets[NX++] = 1;
                            if (bNegY) YOffsets[NY++] = -1; else if (bPosY) YOffsets[NY++] = 1;
                            if (bNegZ) ZOffsets[NZ++] = -1; else if (bPosZ) ZOffsets[NZ++] = 1;

                            for (int32 ix = 0; ix < NX; ++ix)
                            {
                                const int32 DXOff = XOffsets[ix];
                                const int32 LX = LX0 - DXOff * ChunkN;

                                for (int32 iy = 0; iy < NY; ++iy)
                                {
                                    const int32 DYOff = YOffsets[iy];
                                    const int32 LY = LY0 - DYOff * ChunkN;

                                    for (int32 iz = 0; iz < NZ; ++iz)
                                    {
                                        const int32 DZOff = ZOffsets[iz];
                                        const int32 LZ = LZ0 - DZOff * ChunkN;

                                        const int32 NIdx = (DXOff + 1) * 9 + (DYOff + 1) * 3 + (DZOff + 1);
                                        FVoxelChunkData* Data = NeighborData[NIdx];
                                        if (!Data) continue;
                                        if (LX < -1 || LX > MaxHalo ||
                                            LY < -1 || LY > MaxHalo ||
                                            LZ < -1 || LZ > MaxHalo) continue;

                                        Data->At(LX, LY, LZ).Weight = FinalWeight;
                                    }
                                }
                            }
                        }
                    }
                }

                if (bChunkDirty)
                {
                    TouchedChunks.Add(MainKey);
                    if (bNeedNegX) TouchedChunks.Add(FChunkKey(cx - 1, cy, cz, 0));
                    if (bNeedPosX) TouchedChunks.Add(FChunkKey(cx + 1, cy, cz, 0));
                    if (bNeedNegY) TouchedChunks.Add(FChunkKey(cx, cy - 1, cz, 0));
                    if (bNeedPosY) TouchedChunks.Add(FChunkKey(cx, cy + 1, cz, 0));
                    if (bNeedNegZ) TouchedChunks.Add(FChunkKey(cx, cy, cz - 1, 0));
                    if (bNeedPosZ) TouchedChunks.Add(FChunkKey(cx, cy, cz + 1, 0));

                    if (bNeedNegX && bNeedNegY) TouchedChunks.Add(FChunkKey(cx - 1, cy - 1, cz, 0));
                    if (bNeedNegX && bNeedPosY) TouchedChunks.Add(FChunkKey(cx - 1, cy + 1, cz, 0));
                    if (bNeedPosX && bNeedNegY) TouchedChunks.Add(FChunkKey(cx + 1, cy - 1, cz, 0));
                    if (bNeedPosX && bNeedPosY) TouchedChunks.Add(FChunkKey(cx + 1, cy + 1, cz, 0));

                    if (bNeedNegX && bNeedNegZ) TouchedChunks.Add(FChunkKey(cx - 1, cy, cz - 1, 0));
                    if (bNeedNegX && bNeedPosZ) TouchedChunks.Add(FChunkKey(cx - 1, cy, cz + 1, 0));
                    if (bNeedPosX && bNeedNegZ) TouchedChunks.Add(FChunkKey(cx + 1, cy, cz - 1, 0));
                    if (bNeedPosX && bNeedPosZ) TouchedChunks.Add(FChunkKey(cx + 1, cy, cz + 1, 0));

                    if (bNeedNegY && bNeedNegZ) TouchedChunks.Add(FChunkKey(cx, cy - 1, cz - 1, 0));
                    if (bNeedNegY && bNeedPosZ) TouchedChunks.Add(FChunkKey(cx, cy - 1, cz + 1, 0));
                    if (bNeedPosY && bNeedNegZ) TouchedChunks.Add(FChunkKey(cx, cy + 1, cz - 1, 0));
                    if (bNeedPosY && bNeedPosZ) TouchedChunks.Add(FChunkKey(cx, cy + 1, cz + 1, 0));
                }
            }
        }
    }

    if (TouchedChunks.IsEmpty())
    {
        // An edit that hit nothing is not free: the brush box was still walked. Counting it is what
        // separates "clicks are expensive" from "re-meshing is expensive".
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.Calls, 1);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.VoxelWrites, LocalVoxelWrites);
        EditPhase(VoxelChunkTiming::EditCounters.VoxelNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.TotalNs,
            VoxelChunkTiming::NowNs() - EditT0);
        return;
    }

    EditPhase(VoxelChunkTiming::EditCounters.VoxelNs);

    // ═════════════ Phase 2：每个 chunk 局部重建 ═════════════
    const double Now = FPlatformTime::Seconds();
    constexpr int32 CellN = VoxelConfig::ChunkSize;
    int32 ChunksRemeshedLocal = 0;

    for (const FChunkKey& Key : TouchedChunks)
    {
        auto* CachedPtr = ChunkVoxelData.Find(Key);
        if (!CachedPtr || !CachedPtr->IsValid()) continue;

        auto* MeshPtr = ChunkMeshes.Find(Key);
        if (!MeshPtr || !MeshPtr->IsValid()) continue;

        const int32 KVX = Key.X * CellN;
        const int32 KVY = Key.Y * CellN;
        const int32 KVZ = Key.Z * CellN;

        const int32 OMinX = (KVX - 2 > MinGrid.X) ? (KVX - 2) : MinGrid.X;
        const int32 OMinY = (KVY - 2 > MinGrid.Y) ? (KVY - 2) : MinGrid.Y;
        const int32 OMinZ = (KVZ - 2 > MinGrid.Z) ? (KVZ - 2) : MinGrid.Z;
        const int32 OMaxX = (KVX + CellN + 1 < MaxGrid.X) ? (KVX + CellN + 1) : MaxGrid.X;
        const int32 OMaxY = (KVY + CellN + 1 < MaxGrid.Y) ? (KVY + CellN + 1) : MaxGrid.Y;
        const int32 OMaxZ = (KVZ + CellN + 1 < MaxGrid.Z) ? (KVZ + CellN + 1) : MaxGrid.Z;
        if (OMinX > OMaxX || OMinY > OMaxY || OMinZ > OMaxZ) continue;

        const FIntVector CellMin(
            (OMinX - KVX - 2 > 0) ? (OMinX - KVX - 2) : 0,
            (OMinY - KVY - 2 > 0) ? (OMinY - KVY - 2) : 0,
            (OMinZ - KVZ - 2 > 0) ? (OMinZ - KVZ - 2) : 0);
        const FIntVector CellMax(
            (OMaxX - KVX + 1 < CellN - 1) ? (OMaxX - KVX + 1) : (CellN - 1),
            (OMaxY - KVY + 1 < CellN - 1) ? (OMaxY - KVY + 1) : (CellN - 1),
            (OMaxZ - KVZ + 1 < CellN - 1) ? (OMaxZ - KVZ + 1) : (CellN - 1));
        if (CellMin.X > CellMax.X || CellMin.Y > CellMax.Y || CellMin.Z > CellMax.Z) continue;

        ChunkVersions.FindOrAdd(Key)++;

        FVoxelMeshData& MeshData = **MeshPtr;
        const FVector3f Offset(KVX * VoxelSize, KVY * VoxelSize, KVZ * VoxelSize);
        const FIntVector OriginL0(KVX, KVY, KVZ);   // the same corner in LOD0 lattice indices

        MeshData.NormalSourceUsed = (uint8)FTransvoxelMesher::GetNormalSource();
        FTransvoxelMesher::GenerateRegularPartial(
            **CachedPtr, VoxelSize, Offset, OriginL0, CellMin, CellMax, MeshData);
        ++ChunksRemeshedLocal;
        EditPhase(VoxelChunkTiming::EditCounters.MeshNs);

        // ---- Bounds 重算（手写极速版，绕过 FBox 开销）----
        FBox MeshBounds(ForceInit);
        const int32 NumVerts = MeshData.Positions.Num();
        if (NumVerts > 0)
        {
            const FVector3f* PData = MeshData.Positions.GetData();
            FVector MinV(FLT_MAX, FLT_MAX, FLT_MAX);
            FVector MaxV(-FLT_MAX, -FLT_MAX, -FLT_MAX);
            for (int32 i = 0; i < NumVerts; ++i)
            {
                const FVector3f& P = PData[i];
                if (P.X < MinV.X) MinV.X = P.X; else if (P.X > MaxV.X) MaxV.X = P.X;
                if (P.Y < MinV.Y) MinV.Y = P.Y; else if (P.Y > MaxV.Y) MaxV.Y = P.Y;
                if (P.Z < MinV.Z) MinV.Z = P.Z; else if (P.Z > MaxV.Z) MaxV.Z = P.Z;
            }
            MeshBounds = FBox(MinV, MaxV);
        }
        MeshData.Bounds = MeshBounds;
        EditPhase(VoxelChunkTiming::EditCounters.BoundsNs);

        ChunkLastActiveTime[Key] = Now;
        if (MeshData.Bounds.IsValid)
        {
            if (LocalBounds.IsValid) LocalBounds += MeshData.Bounds;
            else                     LocalBounds = MeshData.Bounds;
        }
        //bBoundsDirty = true;

        // ---- 推渲染：深拷贝 ----
        if (FVoxelSceneProxy* Proxy = static_cast<FVoxelSceneProxy*>(SceneProxy))
        {
            auto MeshForRender = MakeShared<FVoxelMeshData, ESPMode::ThreadSafe>(MeshData);
            ENQUEUE_RENDER_COMMAND(AddVoxelChunk)(
                [Proxy, Key, MeshForRender](FRHICommandListImmediate& RHICmdList)
                {
                    Proxy->AddChunk_RenderThread(RHICmdList, Key, MeshForRender);
                });
        }
   /*     else
        {
            PendingPushToSceneProxy.Add(Key);
        }*/
        EditPhase(VoxelChunkTiming::EditCounters.PushNs);

        // ---- PMC 碰撞：只标记，不在这一帧重 cook ----
        // Measured: re-cooking one chunk's physics section costs about as much as meshing it again
        // (~1 ms for a 10k triangle chunk), which made the physics the largest single part of a click
        // (~31 ms of a 53 ms BenchEdit burst, one 75 ms frame in the profiler). The chunks are cooked a
        // few per frame by ProcessDirtyCollisionRebuilds instead, so the same work lands spread over
        // frames that have room for it. Collision stays valid in the meantime - the previous section is
        // still there, it is just up to a frame or two behind the new surface.
        if (ChunkCollisionProxies.Contains(Key))
        {
            MarkCollisionDirty(Key);
        }
        EditPhase(VoxelChunkTiming::EditCounters.CollisionNs);
    }

    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.Calls, 1);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.VoxelWrites, LocalVoxelWrites);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.ChunksRemeshed, ChunksRemeshedLocal);

    // Coarse shells meet this region through the halo of the LOD0 chunks just edited, so the
    // high-resolution plane data a neighbouring transition layer was built from is now stale.
    InvalidateCoarseChunksInBox(MinGrid, MaxGrid);
    EditPhase(VoxelChunkTiming::EditCounters.CoarseNs);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.TotalNs,
        VoxelChunkTiming::NowNs() - EditT0);
}


void UVoxelTerrainComponent::PrewarmCollisionPool(int32 PoolSize)
{
    if (PoolSize <= 0) return;

    CollisionComponentPool.Reserve(PoolSize);

    for (int32 i = 0; i < PoolSize; ++i)
    {
        UProceduralMeshComponent* PMC = NewObject<UProceduralMeshComponent>(this, NAME_None, RF_Transient);
        if (!PMC) continue;

        PMC->SetupAttachment(this);
        PMC->bUseAsyncCooking = true;
        PMC->bUseComplexAsSimpleCollision = true;
        PMC->SetCollisionObjectType(ECC_WorldStatic);
        PMC->SetCollisionResponseToAllChannels(ECR_Block);
        PMC->SetGenerateOverlapEvents(false);
        PMC->SetHiddenInGame(true);
        PMC->SetVisibility(false);
        PMC->RegisterComponent();
        PMC->SetCollisionEnabled(ECollisionEnabled::NoCollision);

        CollisionComponentPool.Add(PMC);
    }
}

UProceduralMeshComponent* UVoxelTerrainComponent::AcquireCollisionComponent()
{
    // The pool is prewarmed for the configured collision box. A bigger box, or CollisionRadius raised from
    // the console, outgrows it - and returning nullptr used to mean the chunk simply got no physics body,
    // with nothing in the log to explain why the ground was not solid.
    if (CollisionComponentPool.Num() == 0)
    {
        UProceduralMeshComponent* Created = NewObject<UProceduralMeshComponent>(this, NAME_None, RF_Transient);
        if (!Created) return nullptr;

        Created->SetupAttachment(this);
        Created->RegisterComponent();
        Created->SetMobility(EComponentMobility::Movable);
        Created->SetCastShadow(false);
        Created->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);

        UE_LOG(LogVoxelTerrain, Verbose,
            TEXT("AcquireCollisionComponent: pool exhausted (prewarmed %d), created an extra component. PrewarmCollisionPool((2*CollisionRadius+1)^3) removes the per-chunk NewObject cost."),
            CollisionComponentPool.Max());
        return Created;
    }

    UProceduralMeshComponent* PMC = CollisionComponentPool.Pop();
    PMC->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
    return PMC;
}

void UVoxelTerrainComponent::ReturnCollisionComponent(UProceduralMeshComponent* PMC)
{
    if (!IsValid(PMC)) return;

    PMC->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    PMC->ClearAllMeshSections();
    CollisionComponentPool.Add(PMC);
}

// ============================================================
// ProcessCollisionQueue（自然场景的碰撞回收 + 创建）
//    编辑触发的碰撞更新已在 RebuildTouchedChunks 里同步处理，不走这里
//
// By design this walks LOD0 chunk keys only (WorldToBaseChunk + FChunkKey(..., 0) below):
// collision exists where the player can actually stand and where ApplyEdit can reach, and both
// are LOD0 concepts. A LOD1/LOD2 stub renders the same ground further away, so giving it a
// physics body would double-collide the same surface and pay the cook cost twice.
// Consequence: with StreamingMaxLOD > 0 the far terrain is visible but has no collision - if a
// gameplay feature ever needs to walk on the coarse ring, it has to request the LOD0 chunks
// under it (raise LOD0RadiusChunksXY/Z), not collide the stubs.
// ============================================================
void UVoxelTerrainComponent::ProcessCollisionQueue()
{
    // Timed because this runs on the game thread from the same ticker as StreamTick: a long collision
    // cook delays the next request batch, which shows up as "LOD0 loads slowly".
    VoxelChunkTiming::FScopedAccumulate CollisionTimer(VoxelChunkTiming::Counters.CollisionNs);
    FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CollisionCalls, 1);
    // ============ 0. 碰撞关闭时全清 ============
    if (!bGenerateCollision)
    {
        for (auto It = ChunkCollisionProxies.CreateIterator(); It; ++It)
        {
            if (UProceduralMeshComponent* PMC = It.Value().Get())
            {
                ReturnCollisionComponent(PMC);
            }
            It.RemoveCurrent();
        }
        DirtyCollisionChunks.Reset();
        return;
    }

    UWorld* World = GetWorld();
    if (!World) return;
    APlayerController* PC = World->GetFirstPlayerController();
    if (!PC) return;
    APawn* Pawn = PC->GetPawnOrSpectator();
    if (!Pawn) return;

    const FIntVector PlayerChunk = WorldToBaseChunk(Pawn->GetActorLocation());

    // ============ 1. 回收：不在半径内的 PMC 归还池子 ============
    for (auto It = ChunkCollisionProxies.CreateIterator(); It; ++It)
    {
        const FChunkKey& K = It.Key();
        const int32 dx = FMath::Abs(K.X - PlayerChunk.X);
        const int32 dy = FMath::Abs(K.Y - PlayerChunk.Y);
        const int32 dz = FMath::Abs(K.Z - PlayerChunk.Z);

        if (dx > CollisionRadius.X || dy > CollisionRadius.Y || dz > CollisionRadius.Z)
        {
            if (UProceduralMeshComponent* PMC = It.Value().Get())
            {
                ReturnCollisionComponent(PMC);
            }
            // No proxy to refresh any more: when this chunk comes back into the collidable box,
            // ProcessCollisionQueue builds its section from the mesh it holds at that moment.
            DirtyCollisionChunks.Remove(K);
            It.RemoveCurrent();
        }
    }

    // ============ 2. 创建：三轴双循环直接生成 KEY ============
    // LOD0 key only - see the note above about collision being an LOD0 concept.
    for (int32 dx = -CollisionRadius.X; dx <= CollisionRadius.X; ++dx)
    {
        for (int32 dy = -CollisionRadius.Y; dy <= CollisionRadius.Y; ++dy)
        {
            for (int32 dz = -CollisionRadius.Z; dz <= CollisionRadius.Z; ++dz)
            {
                FChunkKey Key(PlayerChunk.X + dx, PlayerChunk.Y + dy, PlayerChunk.Z + dz, 0);

                if (ChunkCollisionProxies.Contains(Key)) continue;

                auto* MeshPtr = ChunkMeshes.Find(Key);
                if (!MeshPtr || !MeshPtr->IsValid()) continue;
                const FVoxelMeshData& Mesh = **MeshPtr;
                if (Mesh.Positions.Num() == 0 || Mesh.Indices.Num() == 0) continue;

                UProceduralMeshComponent* PMC = AcquireCollisionComponent();
                if (!PMC) return;

                CookCollisionSection(PMC, Mesh);

                ChunkCollisionProxies.Add(Key, PMC);
            }
        }
    }
}

// ============================================================
// 单个 chunk 碰撞移除
// ============================================================
void UVoxelTerrainComponent::RemoveCollisionForChunk(const FChunkKey& Key)
{
    UProceduralMeshComponent* PMC = ChunkCollisionProxies.FindRef(Key);
    if (IsValid(PMC))
    {
        ReturnCollisionComponent(PMC);
    }
    ChunkCollisionProxies.Remove(Key);
    DirtyCollisionChunks.Remove(Key);
}

// ============================================================
// 一次碰撞写入（自然加载和编辑两条路径共用）
// ============================================================
void UVoxelTerrainComponent::CookCollisionSection(UProceduralMeshComponent* PMC, const FVoxelMeshData& Mesh)
{
    if (!IsValid(PMC)) return;

    const int32 NumVerts = Mesh.Positions.Num();
    const int32 NumIndices = Mesh.Indices.Num();

    // A chunk an edit emptied has no surface left to collide with. Clearing the section is the point:
    // leaving the old one behind would keep blocking the player where the terrain used to be.
    if (NumVerts == 0 || NumIndices == 0)
    {
        PMC->ClearMeshSection(0);
        return;
    }

    // Scratch buffers, kept between calls: a chunk is ~10k vertices and a call per chunk allocates two
    // arrays. Game thread only (the collision tickers), so no sharing to guard.
    CollisionScratchVerts.SetNumUninitialized(NumVerts);
    CollisionScratchTris.SetNumUninitialized(NumIndices);

    const FVector3f* PData = Mesh.Positions.GetData();
    FVector* VData = CollisionScratchVerts.GetData();
    for (int32 i = 0; i < NumVerts; ++i)
    {
        VData[i] = FVector(PData[i]);
    }

    FMemory::Memcpy(CollisionScratchTris.GetData(), Mesh.Indices.GetData(), NumIndices * sizeof(int32));

    // bSRGBConversion (the last argument) is irrelevant here - no vertex colours are passed - and the
    // section is never drawn, only cooked: the proxy that draws this chunk is FVoxelSceneProxy's own.
    PMC->CreateMeshSection_LinearColor(
        0, CollisionScratchVerts, CollisionScratchTris,
        TArray<FVector>(), TArray<FVector2D>(),
        TArray<FLinearColor>(), TArray<FProcMeshTangent>(),
        true, true);
}

// ============================================================
// 编辑后的碰撞：先记脏，下一帧再 cook
// ============================================================
void UVoxelTerrainComponent::MarkCollisionDirty(const FChunkKey& Key)
{
    DirtyCollisionChunks.Add(Key);
}

void UVoxelTerrainComponent::ProcessDirtyCollisionRebuilds()
{
    if (DirtyCollisionChunks.Num() == 0) return;

    if (!bGenerateCollision)
    {
        DirtyCollisionChunks.Reset();
        return;
    }

    // Priority only: the chunks under the pawn have to be right before the next footstep, the ones the
    // brush reached 20 m away can wait for a later frame.
    FIntVector PawnChunk(0, 0, 0);
    bool bHavePawn = false;
    if (UWorld* World = GetWorld())
    {
        if (APlayerController* PC = World->GetFirstPlayerController())
        {
            if (APawn* Pawn = PC->GetPawnOrSpectator())
            {
                PawnChunk = WorldToBaseChunk(Pawn->GetActorLocation());
                bHavePawn = true;
            }
        }
    }

    TArray<FChunkKey> Order;
    Order.Reserve(DirtyCollisionChunks.Num());
    for (const FChunkKey& K : DirtyCollisionChunks)
    {
        Order.Add(K);
    }
    if (bHavePawn)
    {
        Algo::Sort(Order, [&](const FChunkKey& A, const FChunkKey& B)
        {
            const int32 DA = FMath::Max(FMath::Abs(A.X - PawnChunk.X), FMath::Max(FMath::Abs(A.Y - PawnChunk.Y), FMath::Abs(A.Z - PawnChunk.Z)));
            const int32 DB = FMath::Max(FMath::Abs(B.X - PawnChunk.X), FMath::Max(FMath::Abs(B.Y - PawnChunk.Y), FMath::Abs(B.Z - PawnChunk.Z)));
            return DA < DB;
        });
    }

    const int32 Budget = FMath::Clamp(CollisionRebuildsPerTick, 1, 64);
    const double StartTime = FPlatformTime::Seconds();
    constexpr double MaxFrameSeconds = 0.002; // ~2 ms of physics cook per frame, whatever the count says

    int32 Cooked = 0;
    for (const FChunkKey& Key : Order)
    {
        if (Cooked >= Budget && Cooked > 0) break;
        if (Cooked > 0 && FPlatformTime::Seconds() - StartTime > MaxFrameSeconds) break;

        const TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>* MeshPtr = ChunkMeshes.Find(Key);
        TObjectPtr<UProceduralMeshComponent>* ProxyPtr = ChunkCollisionProxies.Find(Key);

        // The chunk was unloaded, or it is outside the collidable box: in both cases there is nothing
        // here to refresh, and the next ProcessCollisionQueue pass builds it from the current mesh.
        if (!MeshPtr || !MeshPtr->IsValid() || !ProxyPtr || !IsValid(ProxyPtr->Get()))
        {
            DirtyCollisionChunks.Remove(Key);
            continue;
        }

        const double CookT0 = FPlatformTime::Seconds();
        CookCollisionSection(ProxyPtr->Get(), **MeshPtr);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.CollisionNs,
            (int64)((FPlatformTime::Seconds() - CookT0) * 1e9));
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::EditCounters.CollisionChunks, 1);

        DirtyCollisionChunks.Remove(Key);
        ++Cooked;
    }
}

// ============================================================
// 清空所有碰撞
// ============================================================
void UVoxelTerrainComponent::ClearAllCollisions()
{
    for (auto& Pair : ChunkCollisionProxies)
    {
        if (UProceduralMeshComponent* PMC = Pair.Value.Get())
        {
            if (IsValid(PMC))
            {
                PMC->DestroyComponent();
            }
        }
    }
    ChunkCollisionProxies.Empty();
    DirtyCollisionChunks.Reset();

    for (UProceduralMeshComponent* PMC : CollisionComponentPool)
    {
        if (IsValid(PMC))
        {
            PMC->DestroyComponent();
        }
    }
    CollisionComponentPool.Empty();
}

// ============================================================
// 表面植被系统
// ============================================================

void UVoxelTerrainComponent::InitBiomeTexture()
{
    CachedBiomeData.Reset();

    if (!BiomeTexture)
    {
        UE_LOG(
            LogVoxelTerrain,
            Warning,
            TEXT("UVoxelTerrainComponent: BiomeTexture is null.")
        );

        return;
    }

    // 获取 Cook 后的平台纹理数据
    FTexturePlatformData* PlatformData =
        BiomeTexture->GetPlatformData();

    if (!PlatformData || PlatformData->Mips.Num() == 0)
    {
        UE_LOG(
            LogVoxelTerrain,
            Error,
            TEXT("UVoxelTerrainComponent: BiomeTexture PlatformData is invalid.")
        );

        return;
    }

    // 获取最高分辨率 Mip
    FTexture2DMipMap& Mip = PlatformData->Mips[0];

    const int32 SizeX = Mip.SizeX;
    const int32 SizeY = Mip.SizeY;

    // 保留原来的正方形纹理使用方式
    if (SizeX < 1 || SizeX != SizeY)
    {
        UE_LOG(
            LogVoxelTerrain,
            Error,
            TEXT("UVoxelTerrainComponent: Invalid BiomeTexture Size: %d x %d"),
            SizeX,
            SizeY
        );

        return;
    }

    const int64 NumPixels64 = (int64)SizeX * SizeY;

    if (NumPixels64 <= 0 || NumPixels64 > MAX_int32)
    {
        UE_LOG(
            LogVoxelTerrain,
            Error,
            TEXT("UVoxelTerrainComponent: Invalid BiomeTexture pixel count.")
        );

        return;
    }

    const int32 NumPixels = (int32)NumPixels64;

    // 根据 Cook 后的实际纹理格式确定读取方式
    int32 BytesPerPixel = 0;
    int32 ChannelOffset = 0;

    switch (PlatformData->PixelFormat)
    {
    case PF_G8:
    {
        // 灰度格式
        BytesPerPixel = 1;
        ChannelOffset = 0;
        break;
    }

    case PF_B8G8R8A8:
    {
        // BGRA8，R 通道位于第 3 个字节
        BytesPerPixel = 4;
        ChannelOffset = 2;
        break;
    }

    case PF_R8G8B8A8:
    {
        // RGBA8，R 通道位于第 1 个字节
        BytesPerPixel = 4;
        ChannelOffset = 0;
        break;
    }

    default:
    {
        UE_LOG(
            LogVoxelTerrain,
            Error,
            TEXT("UVoxelTerrainComponent: Unsupported BiomeTexture PixelFormat: %d"),
            (int32)PlatformData->PixelFormat
        );

        return;
    }
    }

    // 检查 BulkData 大小
    const int64 RequiredSize =
        NumPixels64 * BytesPerPixel;

    const int64 ActualSize =
        Mip.BulkData.GetBulkDataSize();

    if (ActualSize < RequiredSize)
    {
        UE_LOG(
            LogVoxelTerrain,
            Error,
            TEXT("UVoxelTerrainComponent: BiomeTexture BulkData Size Invalid. Required: %lld, Actual: %lld"),
            RequiredSize,
            ActualSize
        );

        return;
    }

    // 锁定纹理数据
    const uint8* P = static_cast<const uint8*>(
        Mip.BulkData.LockReadOnly()
        );

    if (!P)
    {
        UE_LOG(
            LogVoxelTerrain,
            Error,
            TEXT("UVoxelTerrainComponent: Failed to lock BiomeTexture BulkData.")
        );

        return;
    }

    // 读取 R 通道并归一化
    CachedBiomeData.SetNumUninitialized(NumPixels);

    for (int32 i = 0; i < NumPixels; ++i)
    {
        CachedBiomeData[i] =
            P[i * BytesPerPixel + ChannelOffset] / 255.0f;
    }

    // 解锁纹理数据
    Mip.BulkData.Unlock();

    UE_LOG(
        LogVoxelTerrain,
        Log,
        TEXT("UVoxelTerrainComponent: BiomeTexture initialized. Size = %d"),
        SizeX
    );
}



void UVoxelTerrainComponent::DispatchVegetationTask(FChunkKey Key, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh)
{
    // ⭐ 如果没配贴图，或者没填配置表，直接退出
    if (!Mesh.IsValid() || !BiomeTexture || CachedBiomeData.Num() == 0 || VegetationConfigs.Num() == 0) return;

    TWeakObjectPtr<UVoxelTerrainComponent> WeakThis(this);

    const int32 LocalSize = BiomeTexture->GetSizeX();
    //const TArray<float> LocalData = CachedBiomeData;
    //const TArray<FVoxelVegetationConfig> LocalConfigs = VegetationConfigs; // ⭐ 拷贝配置
    const float WorldSize = 100000.f;
    TSharedPtr<std::atomic<int32>> InFlight = WorkerTasksInFlight;
    Async(EAsyncExecution::ThreadPool, [WeakThis, Key, Mesh, LocalSize, WorldSize, InFlight]()
        {
            const FWorkerTaskGuard Guard(InFlight);

            const UVoxelTerrainComponent* Self = WeakThis.Get();
            if (!Self) return;

            // ⭐ 传入配置表
            TArray<FVegetationInstanceData> Results = Self->CalculateVegetationForChunk(
                *Mesh, Key, Self->CachedBiomeData, LocalSize, WorldSize, Self->VegetationConfigs
            );
            AsyncTask(ENamedThreads::GameThread, [WeakThis, Results = MoveTemp(Results)]()
                {
                    if (auto* MainSelf = WeakThis.Get())
                    {
                        if (UWorld* World = MainSelf->GetWorld())
                        {
          

                        }
                    }
                });
        });

}
// ⭐ 独立出来的纯计算函数：无副作用，仅做数学计算
TArray<FVegetationInstanceData> UVoxelTerrainComponent::CalculateVegetationForChunk(
    const FVoxelMeshData& Mesh,
    const FChunkKey& Key,
    const TArray<float>& LocalData,
    int32 LocalSize,
    float WorldSize,
    const TArray<FVoxelVegetationConfig>& Configs) const // ⭐ 接收配置表
{
    const int32 NumVerts = Mesh.Positions.Num();
    TArray<FVegetationInstanceData> FinalResults;
    if (NumVerts == 0 || Configs.Num() == 0) return FinalResults;

    const float InvWorldSize = LocalSize / WorldSize;

    struct FHitData { FVector Location; int32 ConfigIndex; float Radius; };
    TArray<FHitData> Hits;
    Hits.Reserve(NumVerts / 20);

    const uint32 BaseSeed = HashCombine(HashCombine(Key.X, Key.Y), Key.Z);

    for (int32 i = 0; i < NumVerts; ++i)
    {
        // 1. 法线过滤
        if (Mesh.Normals[i].Z <= 0.5f) continue;

        const FVector Pos = FVector(Mesh.Positions[i]);

        // 2. 采样群系贴图
        float FX = Pos.X * InvWorldSize;
        float FY = Pos.Y * InvWorldSize;

        int32 X0 = FMath::FloorToInt(FX) % LocalSize; if (X0 < 0) X0 += LocalSize;
        int32 Y0 = FMath::FloorToInt(FY) % LocalSize; if (Y0 < 0) Y0 += LocalSize;
        int32 X1 = (X0 + 1) % LocalSize;
        int32 Y1 = (Y0 + 1) % LocalSize;

        const float tx = FX - FMath::FloorToFloat(FX);
        const float ty = FY - FMath::FloorToFloat(FY);

        const float Gray = FMath::Lerp(
            FMath::Lerp(LocalData[Y0 * LocalSize + X0], LocalData[Y0 * LocalSize + X1], tx),
            FMath::Lerp(LocalData[Y1 * LocalSize + X0], LocalData[Y1 * LocalSize + X1], tx),
            ty
        );

        const float ID = FMath::FloorToFloat(Gray * 255.f + 0.5f);

        // 3. ⭐ 完全数据驱动：遍历你的配置
        for (int32 c = 0; c < Configs.Num(); ++c)
        {
            const auto& Config = Configs[c];

            // 当前噪点 ID 是否在这个配置的区间内
            if (ID >= Config.MinID && ID <= Config.MaxID)
            {
                // 用确定性随机数做概率判定
                uint32 Seed = HashCombine(BaseSeed, i * 1000 + c);
                Seed ^= Seed >> 16; Seed *= 0x7feb352dU;
                Seed ^= Seed >> 15; Seed *= 0x846ca68bU;
                Seed ^= Seed >> 16;
                float RandVal = (Seed & 0xFFFFFF) * (1.0f / 16777216.0f);

                if (RandVal < Config.Density)
                {
                    Hits.Add({ Pos, c, Config.PlaceRadius });
                }
            }
        }
    }

    if (Hits.Num() == 0) return FinalResults;

    // 4. 防重叠排序（半径大的先占位）
    Hits.Sort([](const FHitData& A, const FHitData& B) {
        return A.Radius > B.Radius;
        });

    // 5. 空间哈希网格防重叠
    const float CellSize = 200.f;
    TMap<FIntPoint, TArray<int32>> Grid;
    FinalResults.Reserve(Hits.Num());

    for (const auto& Hit : Hits)
    {
        const FIntPoint Cell(FMath::FloorToInt(Hit.Location.X / CellSize), FMath::FloorToInt(Hit.Location.Y / CellSize));
        bool bOverlap = false;

        for (int32 dx = -1; dx <= 1 && !bOverlap; ++dx)
        {
            for (int32 dy = -1; dy <= 1 && !bOverlap; ++dy)
            {
                if (const TArray<int32>* Nearby = Grid.Find(FIntPoint(Cell.X + dx, Cell.Y + dy)))
                {
                    for (int32 Idx : *Nearby)
                    {
                        const auto& Existing = FinalResults[Idx];
                        const float MinDist = Configs[Hit.ConfigIndex].PlaceRadius + Configs[Existing.PlantId].PlaceRadius;

                        if (FVector::DistSquared2D(Existing.Location, Hit.Location) < MinDist * MinDist)
                        {
                            bOverlap = true;
                            break;
                        }
                    }
                }
            }
        }

        if (!bOverlap)
        {
            FVegetationInstanceData NewInst;
            NewInst.Location = Hit.Location;
            NewInst.PlantId = Hit.ConfigIndex; // 记录配置索引

            // 6. 随机缩放和旋转
            uint32 ScaleSeed = HashCombine(BaseSeed, (int32)(Hit.Location.X + Hit.Location.Y));
            ScaleSeed ^= ScaleSeed >> 16; ScaleSeed *= 0x7feb352dU;
            float RandScale = (ScaleSeed & 0xFFFFFF) * (1.0f / 16777216.0f);

            const auto& Config = Configs[Hit.ConfigIndex];
            float FinalScale = FMath::Lerp(Config.MinScale, Config.MaxScale, RandScale);

            NewInst.Scale = FVector(FinalScale);
            NewInst.Rotation = FRotator(0.f, RandScale * 360.f, 0.f);

            int32 NewIdx = FinalResults.Add(NewInst);
            Grid.FindOrAdd(Cell).Add(NewIdx);
        }
    }

    return FinalResults;
}

// 植被系统 HISM 对象池逻辑

void UVoxelTerrainComponent::PrewarmHISMPool(int32 PoolSize)
{
    if (PoolSize <= 0) return;
    HISMPool.Reserve(PoolSize);

    for (int32 i = 0; i < PoolSize; ++i)
    {
        UHierarchicalInstancedStaticMeshComponent* HISM = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
        if (!HISM) continue;

        HISM->SetupAttachment(this);
        HISM->RegisterComponent();
        HISM->SetMobility(EComponentMobility::Movable);
        HISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        HISM->bAutoRebuildTreeOnInstanceChanges = false; // 批量添加时提升性能
        HISM->SetVisibility(false); // 先隐藏，用到再开

        HISMPool.Add(HISM);
    }
}

UHierarchicalInstancedStaticMeshComponent* UVoxelTerrainComponent::AcquireHISM(UStaticMesh* Mesh)
{
    if (HISMPool.Num() == 0)
    {
        // 如果池子空了，备用动态扩容（确保不会崩）
        UHierarchicalInstancedStaticMeshComponent* NewHISM = NewObject<UHierarchicalInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
        NewHISM->SetupAttachment(this);
        NewHISM->RegisterComponent();
        NewHISM->SetMobility(EComponentMobility::Movable);
        NewHISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        NewHISM->bAutoRebuildTreeOnInstanceChanges = false;
        return NewHISM;
    }

    UHierarchicalInstancedStaticMeshComponent* HISM = HISMPool.Pop();
    HISM->ClearInstances();
    HISM->SetStaticMesh(Mesh);
    HISM->SetVisibility(true);
    return HISM;
}

void UVoxelTerrainComponent::ReturnHISM(UHierarchicalInstancedStaticMeshComponent* HISM)
{
    if (!IsValid(HISM)) return;

    HISM->ClearInstances(); // 清空所有实例
    HISM->SetVisibility(false);
    HISM->SetStaticMesh(nullptr);
    HISMPool.Add(HISM); // 放回池子
}

// ============================================================
// SelfTestWatertight
//
// Debug mirror of the offline proof in Tools/tv_lod3.py::check(): it walks every resident
// chunk mesh, i.e. the union of the LOD0 window and all coarse shells, and counts each
// undirected triangle edge. Inside the loaded region a manifold surface uses every edge
// exactly twice, once in each direction. Anything else is a crack (count 1), an overlap
// (count > 2) or a winding mismatch (twice, same direction).
//
// Edges whose two endpoints both sit on the outer skin of the loaded region are skipped: there is no
// neighbour beyond the streaming window yet, so an open edge there is expected. Positions are compared on
// a quantum of 1/N of a voxel that the caller controls (SelfTestQuantumPerVoxel, 64 shipped, 1024 as the
// strict probe); vertices shared between a coarse chunk and its finer neighbours are produced by two
// different code paths, and a genuine seam mismatch shows up as a much larger distance than that quantum.
// ============================================================

namespace
{
    /**
     * Quantized world position used as an edge endpoint key, stored as steps from the corner of
     * the checked region rather than as absolute world coordinates.
     *
     * The edge map is by far the largest allocation this check makes - tens of millions of
     * entries - and TSparseArray doubles its storage when it runs out of slots, so the peak sits
     * near twice what the entries themselves need. With 64-bit coordinates an entry is 56 bytes
     * and a LOD<=2 pass over a NormalSource 1 world grew the map by 1235 MiB in a single step and
     * hit the page file limit. The same positions as 32-bit region-relative steps cost 32 bytes:
     * a 2.5 km region at the strict 1/1024 voxel quantum needs 19 bits per axis, so nothing is
     * given up except on absurdly large regions, where RunWatertightCheck narrows the quantum and
     * prints the tolerance it ended up with.
     */
    struct FQuantizedPos
    {
        int32 X = 0;
        int32 Y = 0;
        int32 Z = 0;

        FORCEINLINE bool operator==(const FQuantizedPos& Other) const
        {
            return X == Other.X && Y == Other.Y && Z == Other.Z;
        }

        friend uint32 GetTypeHash(const FQuantizedPos& K)
        {
            return HashCombine(HashCombine(GetTypeHash(K.X), GetTypeHash(K.Y)), GetTypeHash(K.Z));
        }
    };

    struct FEdgeKey
    {
        FQuantizedPos A;
        FQuantizedPos B;

        FORCEINLINE bool operator==(const FEdgeKey& Other) const
        {
            return A == Other.A && B == Other.B;
        }

        friend uint32 GetTypeHash(const FEdgeKey& K)
        {
            return HashCombine(GetTypeHash(K.A), GetTypeHash(K.B));
        }
    };

    struct FEdgeStat
    {
        int32 Count = 0;
        int32 DirectionSum = 0;
    };

    // FVertexPosKey / FEdgePosKey live in VoxelVertexKey.h now: FTransvoxelMesher welds normals by
    // the same bitwise identity, so the key cannot stay private to this file.
}

int32 UVoxelTerrainComponent::SelfTestWatertight() const
{
	return RunWatertightCheck(VoxelLOD::MaxLOD);
}

// How far the resident set is from a settled one. A chunk that is missing or on its way out is a
// streaming state, not a mesh defect, and the watertight verdict has to say which of the two it is
// looking at.
int64 UVoxelTerrainComponent::CountUnsettledChunks(int32 MaxLODToCheck, int64 OutMissing[VoxelLOD::MaxLOD + 1], int64 OutPendingUnload[VoxelLOD::MaxLOD + 1]) const
{
	int64 Total = 0;
	if (OutMissing)
	{
		for (int32 i = 0; i <= VoxelLOD::MaxLOD; ++i) OutMissing[i] = 0;
	}
	if (OutPendingUnload)
	{
		for (int32 i = 0; i <= VoxelLOD::MaxLOD; ++i) OutPendingUnload[i] = 0;
	}

	// Window cells nothing meshes yet.
	for (const VoxelLOD::FLODWindow& W : CachedWindows)
	{
		if (W.LOD > MaxLODToCheck) continue;

		int64 Missing = 0;
		for (int32 X = W.Lo[0]; X < W.Hi[0]; ++X)
		{
			for (int32 Y = W.Lo[1]; Y < W.Hi[1]; ++Y)
			{
				for (int32 Z = W.Lo[2]; Z < W.Hi[2]; ++Z)
				{
					const FChunkKey Key(X, Y, Z, W.LOD);
					if (ChunkMeshes.Contains(Key)) continue;
					if (RequestedChunks.Contains(Key)) continue;
					if (VoxelLOD::IsCoveredByFiner(Key, CachedWindows)) continue;
					++Missing;
				}
			}
		}

		if (OutMissing) OutMissing[FMath::Clamp(W.LOD, 0, VoxelLOD::MaxLOD)] = Missing;
		Total += Missing;
	}

	// Resident chunks their own window no longer wants. StreamTick keeps them until UnloadDelay has
	// passed, so for a few seconds they sit on top of the finer chunks that replaced them - which shows
	// up as overlaps, and as cracks once they are gone but their coarse neighbour still carries a
	// transition mask pointing at them.
	for (const auto& Pair : ChunkMeshes)
	{
		const FChunkKey& Key = Pair.Key;
		if (Key.LOD > MaxLODToCheck) continue;

		const int32 L = FMath::Clamp(Key.LOD, 0, VoxelLOD::MaxLOD);
		if (L >= CachedWindows.Num()) continue;
		const VoxelLOD::FLODWindow& W = CachedWindows[L];

		bool bInsideWindow = true;
		for (int32 a = 0; a < 3; ++a)
		{
			const int32 Idx = VoxelLOD::AxisIndex(Key, a);
			if (Idx < W.Lo[a] - 1 || Idx >= W.Hi[a] + 1) { bInsideWindow = false; break; }
		}

		if (bInsideWindow && !VoxelLOD::IsCoveredByFiner(Key, CachedWindows)) continue;

		if (OutPendingUnload) ++OutPendingUnload[L];
		++Total;
	}

	return Total;
}

// Overload used by the console commands so a single LOD interface can be isolated:
// MaxLODToCheck = 0 checks only LOD0 (must always be clean), 1 adds the LOD0/LOD1 seams, etc.
int32 UVoxelTerrainComponent::RunWatertightCheck(int32 MaxLODToCheck, int32 MaxDetailReports) const
{
	MaxLODToCheck = FMath::Clamp(MaxLODToCheck, 0, VoxelLOD::MaxLOD);

	const double VoxelSize = VoxelConfig::VoxelSize;
	if (VoxelSize <= 0.0) return -1;

	// Vertex identity tolerance. Each side of an LOD interface re-derives the same crossing: both mesher
	// paths evaluate it once with VoxelLOD::LatticeCrossPoint, on endpoints lifted into the shared LOD0
	// lattice and in a form that gives the same answer whichever end of the edge the caller starts from, so
	// the two sides round the same double to the same float and a real crack no longer hides inside a
	// rounding margin. The quantum stays configurable: 1024 is the strict probe, 64 is the shipped one, and
	// -1 is the strictest this check can express - as many steps per voxel as the 32-bit edge keys carry over
	// the region being measured, resolved below once the region is known.
	const bool bFinestQuantum = (SelfTestQuantumPerVoxel <= 0);
	const double RequestedQuantum = (double)FMath::Max(1, SelfTestQuantumPerVoxel) / VoxelSize;

	FBox Region(ForceInit);
	int64 ChunksPerLod[VoxelLOD::MaxLOD + 1] = { 0 };
	int64 TrisPerLod[VoxelLOD::MaxLOD + 1] = { 0 };

	for (const auto& Pair : ChunkMeshes)
	{
		if (Pair.Key.LOD > MaxLODToCheck) continue;
		if (!Pair.Value.IsValid() || !Pair.Value->Bounds.IsValid) continue;

		Region += Pair.Value->Bounds;
		const int32 L = FMath::Clamp(Pair.Key.LOD, 0, VoxelLOD::MaxLOD);
		++ChunksPerLod[L];
		TrisPerLod[L] += (int64)Pair.Value->Indices.Num() / 3;
	}

	if (!Region.IsValid)
	{
		UE_LOG(LogVoxelTerrain, Warning, TEXT("SelfTest: no resident chunk meshes at LOD <= %d."), MaxLODToCheck);
		return -1;
	}

	// ---- how much the edge table further down is allowed to cost ----
	// It is the largest allocation in this check and, on this plugin's resident set, the largest allocation
	// in a whole session: a LOD<=2 pass over the shipped windows holds ~22 million edges. Four of the crash
	// reports under Saved/Crashes are this allocation dying - "Ran out of memory allocating 1295405248
	// (1235.4 MiB) bytes ... 页面文件太小，无法完成操作" (the page file is too small to complete the operation),
	// every time in the pass that follows the LOD<=1 verdict, on a 16 GiB machine whose commit was already
	// mostly chunk meshes.
	//
	// An entry costs the 32-byte key+value pair, a hash bucket, and TSparseArray's bookkeeping (a bitmap
	// word and an id slot per element): the model below says 48 bytes, and the line printed after the table
	// is filled measures it - 42.9 B/entry at LOD<=0 and 42.5 B/entry at LOD<=2 of process commit per entry
	// reserved (Saved/Logs/World_x_m0_64.log). The model is deliberately the pessimistic side of the two,
	// because the only cost a budget check can misjudge is the one that crashes. What was wrong before was
	// not the number but the operand: the old model ("key + value, times two") was applied to a fixed
	// reserve of up to 32 million entries, and Reserve(N) is itself one allocation of about N * 48 bytes -
	// the over-generous reserve was the allocation that failed.
	//
	// If the estimate does not fit, the check narrows itself to the LODs that do (the outer shells are the
	// expensive ones) and reports which LODs the verdict then covers; if even a LOD0-only pass would not
	// fit, it declines to run. A watertight pass that says "did not run" is worth more than a crash report
	// with no verdict in it.
	const int64 BytesPerEdge = (int64)sizeof(FEdgeKey) + (int64)sizeof(FEdgeStat) + 16;

	int64 CommitFreeBytes = 0;
	int64 PhysicalFreeBytes = 0;
	QueryMemoryHeadroom(CommitFreeBytes, PhysicalFreeBytes);

	// The hard bound is commit, because commit is what UE 5.8 runs out of (GenericPlatformMemory.cpp, and the
	// "页面文件太小" error the crash reports carry): FPlatformMemory::GetStats().AvailableVirtual is
	// min(ullAvailVirtual, ullAvailPageFile) on Windows (WindowsPlatformMemory.cpp:331-340), i.e. the page
	// file limit minus what every process has committed.
	//
	// It used to be half of that headroom, and that half is what refused a verdict rather than what
	// protected the process: a LOD<=2 pass on a NormalSource 1 world wanted 0.99 GiB on a machine with
	// 1.47 GiB of commit headroom and was narrowed to LOD<=1 for no reason (Saved/Logs/World_g5_m1.log).
	// The map is reserved from the same triangle count that sizes the budget, so the two risks the /2 was
	// paying for are both bounded:
	//   - the estimate undershooting, which is measured rather than assumed: the shipped LOD<=2 set counts
	//     22 199 875 internal + 24 022 skipped = 22 223 897 edges against 1.5 x 14 807 964 = 22 211 946
	//     estimated (Saved/Logs/World_verify_64.log), 0.05 % over. The reserve below is written 25 % above
	//     the estimate, so a map that is slightly bigger than the estimate never has to grow at all.
	//   - everything else allocating while the pass runs (the streaming world is not stopped). That is what
	//     MemoryGuardReserveMB is for, and the guard is what keeps it available, so the margin is taken
	//     from it rather than from half the headroom.
	const int64 EdgeSafetyMarginBytes = FMath::Max((int64)256 * 1024 * 1024,
		(int64)FMath::Max(0, MemoryGuardReserveMB) * 1024 * 1024);
	const int64 EdgeBudget = FMath::Max<int64>(0, CommitFreeBytes - EdgeSafetyMarginBytes);

	auto SumTris = [&](int32 ThroughLOD) -> int64
	{
		int64 Sum = 0;
		for (int32 L = 0; L <= ThroughLOD; ++L) Sum += TrisPerLod[L];
		return Sum;
	};
	auto SumChunks = [&](int32 ThroughLOD) -> int64
	{
		int64 Sum = 0;
		for (int32 L = 0; L <= ThroughLOD; ++L) Sum += ChunksPerLod[L];
		return Sum;
	};
	// A closed triangulated surface has about 1.5 edges per triangle. The estimate only has to be in the
	// right ballpark, and it is: the shipped LOD<=2 set counts 22 199 875 internal + 24 022 skipped =
	// 22 223 897 distinct edges against 1.5 x 14 807 964 = 22 211 946 estimated
	// (Saved/Logs/World_verify_64.log), 0.05 % over.
	auto EstimatedEdgesFor = [&](int32 ThroughLOD) -> int64
	{
		return (SumTris(ThroughLOD) * 3) / 2;
	};

	// What the map is actually reserved for - which is what the budget has to cover. 25 % above the estimate,
	// so a set that turns out a little bigger than the estimate never makes TSparseArray grow, and growing is
	// the one allocation this pass cannot predict or bound. Every test below is written against this number
	// rather than against the bare estimate: comparing the estimate alone let the reserve cost 25 % more than
	// the budget the pass had just been cleared against, which is the same mistake as the old fixed reserve
	// in a smaller hat.
	auto ReservedEdgesFor = [&](int32 ThroughLOD) -> int64
	{
		const int64 Estimate = EstimatedEdgesFor(ThroughLOD);
		return Estimate + FMath::Max<int64>(1024, Estimate / 4);
	};

	int64 EstimatedEdges = EstimatedEdgesFor(MaxLODToCheck);
	int64 ReservedEdges = ReservedEdgesFor(MaxLODToCheck);

	// Physical headroom is not a reason to refuse the verdict: a pass that does not fit in RAM pages against
	// the page file, which is slow rather than fatal, and a watertight answer that arrived late beats one that
	// was declined. It is reported, because a pass that pages for a minute is something the caller should know
	// is happening.
	//
	// The threshold is the raw free physical memory, not the commit headroom minus a margin: paging is a
	// question about RAM, and mixing the streaming margin into it is what made the warning unreachable - on
	// the NormalSource 1 run it wanted a table bigger than 1.41 GiB while the pass that ran was 0.62 GiB, so
	// the warning never printed once and the paging path was never observed. It is recomputed after the LOD
	// narrowing below, so it describes the pass that is really about to run, and it is checked against what
	// actually happened by the measured line printed after the table is filled.
	bool bWillPage = ReservedEdges * BytesPerEdge > PhysicalFreeBytes;

	if (ReservedEdges * BytesPerEdge > EdgeBudget)
	{
		int32 FittedLOD = -1;
		for (int32 L = 0; L <= MaxLODToCheck; ++L)
		{
			if (ReservedEdgesFor(L) * BytesPerEdge > EdgeBudget) break;
			FittedLOD = L;
		}

		UE_LOG(LogVoxelTerrain, Warning,
			TEXT("SelfTest watertight: the edge table for LOD<=%d needs an estimated %.2f GiB (reserve included) and only %.2f GiB can be committed here (commit headroom %.2f GiB minus a %.2f GiB margin for the streaming world that keeps allocating during the pass, physical headroom %.2f GiB): triangles=%lld, resident chunks=%d. %s"),
			MaxLODToCheck,
			(double)(ReservedEdges * BytesPerEdge) / (1024.0 * 1024.0 * 1024.0),
			(double)EdgeBudget / (1024.0 * 1024.0 * 1024.0),
			(double)CommitFreeBytes / (1024.0 * 1024.0 * 1024.0),
			(double)EdgeSafetyMarginBytes / (1024.0 * 1024.0 * 1024.0),
			(double)PhysicalFreeBytes / (1024.0 * 1024.0 * 1024.0),
			SumTris(MaxLODToCheck),
			SumChunks(MaxLODToCheck),
			FittedLOD >= 0
				? *FString::Printf(TEXT("Checking LOD<=%d instead, so LOD%d and above are not covered by this verdict; reduce StreamingMaxLOD or the streaming radius (VoxelTerrain.StreamRadius) for a verdict on the whole set."), FittedLOD, FittedLOD + 1)
				: *FString::Printf(TEXT("Even a LOD0-only pass would need %.2f GiB, so this check is skipped."),
					(double)(ReservedEdgesFor(0) * BytesPerEdge) / (1024.0 * 1024.0 * 1024.0)));

		if (FittedLOD < 0) return -1;

		MaxLODToCheck = FittedLOD;
		EstimatedEdges = EstimatedEdgesFor(MaxLODToCheck);
		ReservedEdges = ReservedEdgesFor(MaxLODToCheck);
		bWillPage = ReservedEdges * BytesPerEdge > PhysicalFreeBytes;

		// Re-measure the region over the range that is actually being checked, before the quantum, the
		// 32-bit span test and the skin margin are all derived from it.
		Region = FBox(ForceInit);
		for (const auto& Pair : ChunkMeshes)
		{
			if (Pair.Key.LOD > MaxLODToCheck) continue;
			if (!Pair.Value.IsValid() || !Pair.Value->Bounds.IsValid) continue;
			Region += Pair.Value->Bounds;
		}
	}

	// Quantized positions are steps from the region corner, so the widest span in the region has
	// to fit the int32 range with room left over for a vertex sitting just outside the bounds. If
	// it does not, the quantum is narrowed to whatever does fit and the effective tolerance is
	// printed out: a coarser tolerance merges candidate cracks, so that is a measurement the
	// caller has to see rather than something to do quietly.
	const double MaxSpan = FMath::Max(FMath::Abs(Region.Max.X - Region.Min.X),
		FMath::Max(FMath::Abs(Region.Max.Y - Region.Min.Y), FMath::Abs(Region.Max.Z - Region.Min.Z)));
	double Quantum = RequestedQuantum;
	const double Headroom = (double)MAX_int32 * 0.25;
	if (bFinestQuantum)
	{
		// The strictest probe this check can express, derived from the region instead of guessed: as many
		// steps per voxel as the int32 keys carry, with the same quarter-range headroom the coarsening path
		// below uses. It is stated against the spacing of the stored floats themselves, because that is the
		// claim it is making - two positions one bit apart have to land on different keys. float32 spacing at
		// a magnitude M is at most epsilon * M (within a factor of two of the real ulp, and this is the
		// pessimistic side), so the comparison is a bound rather than an exact ulp.
		Quantum = Headroom / FMath::Max(1.0, MaxSpan);
		double Extent = 1.0;
		for (const double V : { (double)Region.Max.X, (double)Region.Min.X, (double)Region.Max.Y,
			(double)Region.Min.Y, (double)Region.Max.Z, (double)Region.Min.Z })
		{
			Extent = FMath::Max(Extent, FMath::Abs(V));
		}
		const double FloatSpacingCm = (double)FLT_EPSILON * Extent;
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SelfTest watertight: strictest probe this region allows: %.0f steps per voxel (a key every %.6f cm, region spans %.0f cm) against a float32 spacing of at most %.6f cm at these coordinates -> %s"),
			Quantum * VoxelSize, 1.0 / Quantum, MaxSpan, FloatSpacingCm,
			(1.0 / Quantum) < FloatSpacingCm
				? TEXT("positions that differ by one bit get different keys")
				: TEXT("positions one bit apart may still share a key, so this region is too large for a bitwise verdict"));
	}
	else if (MaxSpan * Quantum > Headroom)
	{
		Quantum = Headroom / FMath::Max(1.0, MaxSpan);
		UE_LOG(LogVoxelTerrain, Warning,
			TEXT("SelfTest: region spans %.0f cm, quantum narrowed from %d to %.0f steps per voxel to fit the 32-bit edge keys (effective tolerance %.6f cm)."),
			MaxSpan, FMath::Max(1, SelfTestQuantumPerVoxel), Quantum * VoxelSize, 1.0 / Quantum);
	}

	const FVector3f Origin((float)Region.Min.X, (float)Region.Min.Y, (float)Region.Min.Z);

	auto Quantize = [&](const FVector3f& P) -> FQuantizedPos
	{
		FQuantizedPos K;
		K.X = (int32)FMath::RoundToDouble(((double)P.X - (double)Origin.X) * Quantum);
		K.Y = (int32)FMath::RoundToDouble(((double)P.Y - (double)Origin.Y) * Quantum);
		K.Z = (int32)FMath::RoundToDouble(((double)P.Z - (double)Origin.Z) * Quantum);
		return K;
	};

	auto UnQuantize = [&](const FQuantizedPos& K) -> FVector
	{
		return FVector((double)Origin.X + (double)K.X / Quantum,
			(double)Origin.Y + (double)K.Y / Quantum,
			(double)Origin.Z + (double)K.Z / Quantum);
	};

	// Skin margin: a vertex sitting on the region's outer face is a cut boundary of the sampled region,
	// not a crack, and its edge is legitimately used once. Two quantization steps is all that needs to
	// cover; anything wider starts swallowing the LOD skin, which is exactly where the coarse/fine seam
	// lives - and at Quantum steps per cm, Quantum * 2 is hundreds of cm, not two steps.
	const double Eps = 2.0 / Quantum;
	auto OnSkin = [&](const FQuantizedPos& K) -> bool
	{
		const FVector W = UnQuantize(K);
		const bool bMin = (FMath::Abs(W.X - Region.Min.X) < Eps) || (FMath::Abs(W.Y - Region.Min.Y) < Eps)
			|| (FMath::Abs(W.Z - Region.Min.Z) < Eps);
		const bool bMax = (FMath::Abs(W.X - Region.Max.X) < Eps) || (FMath::Abs(W.Y - Region.Max.Y) < Eps)
			|| (FMath::Abs(W.Z - Region.Max.Z) < Eps);
		return bMin || bMax;
	};

	TMap<FEdgeKey, FEdgeStat> Edges;
	if (bWillPage)
	{
		UE_LOG(LogVoxelTerrain, Warning,
			TEXT("SelfTest watertight: the edge table is bigger than the %.2f GiB of physical memory free, so this pass will page against the page file and take a while. The verdict still runs."),
			(double)PhysicalFreeBytes / (1024.0 * 1024.0 * 1024.0));
	}
	// Reserved for ReservedEdges, capped by the budget: the estimate + 25 % above, so a map that turns out
	// slightly bigger than the estimate never has to grow (see the budget note above for why the reserve, and
	// not the bare estimate, is the number the budget is tested against).
	const int64 ReserveEdges = FMath::Clamp(ReservedEdges, (int64)65536,
		FMath::Max<int64>(65536, EdgeBudget / BytesPerEdge));
	const int64 CommitBeforeTable = FPlatformMemory::GetStats().UsedVirtual;
	const int64 PhysicalBeforeTable = FPlatformMemory::GetStats().UsedPhysical;
	Edges.Reserve((int32)ReserveEdges);

	int32 SkippedBoundary = 0;

	for (const auto& Pair : ChunkMeshes)
	{
		if (Pair.Key.LOD > MaxLODToCheck) continue;
		if (!Pair.Value.IsValid()) continue;

		const FVoxelMeshData& Mesh = *Pair.Value;
		const int32 NumTris = Mesh.Indices.Num() / 3;

		for (int32 t = 0; t < NumTris; ++t)
		{
			const int32 I0 = Mesh.Indices[t * 3 + 0];
			const int32 I1 = Mesh.Indices[t * 3 + 1];
			const int32 I2 = Mesh.Indices[t * 3 + 2];
			if (!Mesh.Positions.IsValidIndex(I0) || !Mesh.Positions.IsValidIndex(I1) || !Mesh.Positions.IsValidIndex(I2))
			{
				continue;
			}

			const FQuantizedPos P[3] = {
				Quantize(Mesh.Positions[I0]),
				Quantize(Mesh.Positions[I1]),
				Quantize(Mesh.Positions[I2])
			};

			if (P[0] == P[1] || P[1] == P[2] || P[0] == P[2]) continue;

			const int32 Loop[3][2] = { { 0, 1 }, { 1, 2 }, { 2, 0 } };

			for (int32 e = 0; e < 3; ++e)
			{
				const FQuantizedPos& PA = P[Loop[e][0]];
				const FQuantizedPos& PB = P[Loop[e][1]];

				const bool bForward = (PA.X < PB.X)
					|| (PA.X == PB.X && PA.Y < PB.Y)
					|| (PA.X == PB.X && PA.Y == PB.Y && PA.Z <= PB.Z);

				FEdgeKey Key;
				Key.A = bForward ? PA : PB;
				Key.B = bForward ? PB : PA;

				if (OnSkin(Key.A) && OnSkin(Key.B))
				{
					++SkippedBoundary;
					continue;
				}

				FEdgeStat& Stat = Edges.FindOrAdd(Key);
				++Stat.Count;
				Stat.DirectionSum += bForward ? 1 : -1;
			}
		}
	}

	// What the table really cost, next to what the model said it would cost. BytesPerEdge is only a model,
	// and the model is what decides whether a verdict runs at all, so the measured figure belongs in the
	// log: a change in TMap's layout or in FEdgeKey/FEdgeStat then shows up as a number here instead of as
	// a crash report. GetAllocatedSize covers the pair array and its allocation flags; the process commit
	// delta is everything, including the hash index, which is the number the budget has to match.
	{
		const int64 Entries = (int64)Edges.Num();
		const int64 AllocatedBytes = (int64)Edges.GetAllocatedSize();
		const auto After = FPlatformMemory::GetStats();
		const int64 CommitDelta = After.UsedVirtual - CommitBeforeTable;
		const int64 PhysicalDelta = After.UsedPhysical - PhysicalBeforeTable;
		// Commit above the physical working set is memory that only the page file is backing, which is the
		// difference between "this pass was slow" and "this pass was fine", measured instead of predicted.
		const bool bPaged = CommitDelta > PhysicalDelta + 64 * 1024 * 1024;
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SelfTest watertight edge table: reserved %lld entries, %lld used, arrays %.2f GiB, process commit %+.2f GiB (%.1f B per entry reserved, %.1f B per entry used), physical working set %+.2f GiB -> %s, against a model of %.1f B/entry and a budget of %.2f GiB"),
			ReserveEdges, Entries,
			(double)AllocatedBytes / (1024.0 * 1024.0 * 1024.0),
			(double)CommitDelta / (1024.0 * 1024.0 * 1024.0),
			ReserveEdges ? (double)CommitDelta / (double)ReserveEdges : 0.0,
			Entries ? (double)CommitDelta / (double)Entries : 0.0,
			(double)PhysicalDelta / (1024.0 * 1024.0 * 1024.0),
			bPaged ? TEXT("this pass committed more than it touched in RAM, so part of it ran on the page file")
				: TEXT("this pass stayed inside physical memory"),
			(double)BytesPerEdge,
			(double)EdgeBudget / (1024.0 * 1024.0 * 1024.0));
	}

	// Attribute every problem edge to the chunks that own it, so a fault shows up as a handful of
	// chunk keys instead of a global number.
	TMap<FChunkKey, int32> ProblemChunks;
	int32 Cracks = 0;
	int32 Overlaps = 0;
	int32 BadWinding = 0;
	FVector FirstProblemPos(0, 0, 0);
	bool bHaveProblem = false;

	// Problem edges worth dumping in full (each one costs a second mesh traversal entry, so the
	// caller caps them).
	TMap<FEdgeKey, FEdgeStat> Detailed;

	for (const auto& Pair : Edges)
	{
		const FEdgeStat& S = Pair.Value;

		if (S.Count == 1) ++Cracks;
		else if (S.Count > 2) ++Overlaps;
		else if (S.DirectionSum != 0) ++BadWinding;
		else continue;

		const FVector Mid = (UnQuantize(Pair.Key.A) + UnQuantize(Pair.Key.B)) * 0.5;

		for (int32 L = 0; L <= MaxLODToCheck; ++L)
		{
			const double ChunkWorld = VoxelLOD::ChunkWorldSize(L);
			const FChunkKey Candidate(
				(int32)VoxelLOD::FloorDiv((int64)FMath::FloorToDouble(Mid.X / ChunkWorld), 1),
				(int32)VoxelLOD::FloorDiv((int64)FMath::FloorToDouble(Mid.Y / ChunkWorld), 1),
				(int32)VoxelLOD::FloorDiv((int64)FMath::FloorToDouble(Mid.Z / ChunkWorld), 1),
				L);

			if (ChunkMeshes.Contains(Candidate))
			{
				++ProblemChunks.FindOrAdd(Candidate);
			}
		}

		if (!bHaveProblem)
		{
			FirstProblemPos = Mid;
			bHaveProblem = true;
		}

		if (MaxDetailReports > 0 && Detailed.Num() < MaxDetailReports)
		{
			Detailed.Add(Pair.Key, S);
		}
	}

	const int32 Problems = Cracks + Overlaps + BadWinding;

	int64 MissingPerLod[VoxelLOD::MaxLOD + 1] = { 0 };
	int64 PendingUnloadPerLod[VoxelLOD::MaxLOD + 1] = { 0 };
	const int64 UnsettledTotal = CountUnsettledChunks(MaxLODToCheck, MissingPerLod, PendingUnloadPerLod);

	// How much the windows demand versus what is actually resident: a window that is still filling, or
	// one whose chunks have not been reclaimed yet, is a streaming problem, not a mesher problem.
	for (int32 L = 0; L <= MaxLODToCheck; ++L)
	{
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SelfTest  LOD%d: resident chunks=%lld tris=%lld requested=%d unfilled window cells=%lld pending-unload resident=%lld"),
			L, ChunksPerLod[L], TrisPerLod[L], RequestedChunks.Num(), MissingPerLod[L], PendingUnloadPerLod[L]);
	}

	// How far the resident set actually reaches, in that LOD's own chunk indices, and how many resident
	// chunks sit outside the strict window (kept by the one chunk of unload slack, or by an idle timer that
	// has not expired yet). A stub outside the window pushes the region skin outward, which is what turns an
	// open shell face at the edge of a window from "boundary, ignored" into "crack": the open face is no
	// longer on the outer skin of the checked set. Comparing the index range with the StreamDiag window is
	// how a stub is told apart from a genuine seam fault.
	for (int32 L = 0; L <= MaxLODToCheck; ++L)
	{
		if (ChunksPerLod[L] == 0) continue;

		int32 Lo[3], Hi[3];
		for (int32 a = 0; a < 3; ++a) { Lo[a] = MAX_int32; Hi[a] = -MAX_int32; }
		int64 OutsideStrict = 0;

		for (const auto& Pair : ChunkMeshes)
		{
			if (Pair.Key.LOD != L || !Pair.Value.IsValid()) continue;

			bool bStrict = true;
			for (int32 a = 0; a < 3; ++a)
			{
				const int32 Idx = VoxelLOD::AxisIndex(Pair.Key, a);
				if (Idx < Lo[a]) Lo[a] = Idx;
				if (Idx > Hi[a]) Hi[a] = Idx;
				if (L < CachedWindows.Num())
				{
					const VoxelLOD::FLODWindow& W = CachedWindows[L];
					if (Idx < W.Lo[a] || Idx >= W.Hi[a]) bStrict = false;
				}
			}
			if (!bStrict) ++OutsideStrict;
		}

		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SelfTest  LOD%d: resident index range [%d..%d)x[%d..%d)x[%d..%d), resident outside its window=%lld"),
			L, Lo[0], Hi[0], Lo[1], Hi[1], Lo[2], Hi[2], OutsideStrict);
	}

	// Does each resident coarse mesh still describe the neighbourhood it is standing in? A re-mesh that was
	// dispatched, counted, and then never accepted leaves a chunk whose mesh is out of step with its transition
	// mask: no band where a finer neighbour now stands, or a band where that neighbour is gone. The edge census
	// below reads that as thousands of cracks concentrated in a few dozen chunks - which is how it is told apart
	// from a seam rule that is wrong everywhere.
	{
		int64 MaskDisagree = 0, MaskDisagreeRequested = 0, MaskDisagreeRemeshing = 0, MaskChecked = 0;
		for (const auto& Pair : ChunkMeshes)
		{
			const FChunkKey& Key = Pair.Key;
			if (Key.LOD <= 0 || !Pair.Value.IsValid()) continue;
			++MaskChecked;
			const uint8* Stored = ChunkTransitionMasks.Find(Key);
			const uint8 Now = TransitionMaskFor(Key);
			if (Stored && *Stored == Now) continue;

			++MaskDisagree;
			const bool bRequested = RequestedChunks.Contains(Key);
			const bool bRemeshing = RemeshingChunks.Contains(Key);
			if (bRequested) ++MaskDisagreeRequested;
			if (bRemeshing) ++MaskDisagreeRemeshing;

			if (MaskDisagree <= 8)
			{
				UE_LOG(LogVoxelTerrain, Warning,
					TEXT("  SelfTest mask: chunk (%d, %d, %d) LOD%d mesh carries mask=%d, its neighbours now need %d (requested=%d remeshing=%d in-window=%d)"),
					Key.X, Key.Y, Key.Z, Key.LOD, Stored ? (int32)*Stored : -1, (int32)Now,
					bRequested ? 1 : 0, bRemeshing ? 1 : 0, IsInStreamingWindow(Key) ? 1 : 0);
			}
		}
		if (MaskDisagree > 0)
		{
			UE_LOG(LogVoxelTerrain, Warning,
				TEXT("SelfTest mask agreement: %lld of %lld coarse resident meshes disagree with their neighbours' mask (%lld of them have a task in flight)"),
				MaskDisagree, MaskChecked, MaskDisagreeRemeshing);
		}
		else
		{
			UE_LOG(LogVoxelTerrain, Display,
				TEXT("SelfTest mask agreement: %lld coarse resident meshes all match their neighbours' mask"), MaskChecked);
		}
	}

	UE_LOG(LogVoxelTerrain, Display,
		TEXT("SelfTest watertight (LOD<=%d, vertex tolerance 1/%d voxel): internal edges=%d skipped boundary edges=%d"),
		MaxLODToCheck, (int32)FMath::RoundToDouble(Quantum * VoxelSize), Edges.Num(), SkippedBoundary);

	if (Problems == 0)
	{
		UE_LOG(LogVoxelTerrain, Display, TEXT("SelfTest watertight: RESULT WATERTIGHT"));
		if (UnsettledTotal > 0)
		{
			UE_LOG(LogVoxelTerrain, Warning,
				TEXT("  note: streaming is not settled yet, %lld chunk(s) are missing or pending unload - this verdict only covers what is resident."),
				UnsettledTotal);
		}
	}
	else
	{
		UE_LOG(LogVoxelTerrain, Error,
			TEXT("SelfTest watertight: cracks=%d overlaps=%d winding=%d -> %s"),
			Cracks, Overlaps, BadWinding,
			(UnsettledTotal > 0) ? TEXT("RESULT BROKEN (STREAMING NOT SETTLED)") : TEXT("RESULT BROKEN"));

		if (UnsettledTotal > 0)
		{
			UE_LOG(LogVoxelTerrain, Error,
				TEXT("  streaming is mid-move: %lld demanded chunk(s) at LOD<=%d are neither resident, requested nor covered, and %lld resident chunk(s) are outside their window or covered by a finer one and only waiting for UnloadDelay. Re-run once the StreamDiag resident counts stop changing before reading this as a mesh defect."),
				MissingPerLod[0] + MissingPerLod[1] + MissingPerLod[2] + MissingPerLod[3], MaxLODToCheck,
				PendingUnloadPerLod[0] + PendingUnloadPerLod[1] + PendingUnloadPerLod[2] + PendingUnloadPerLod[3]);

			if (GuardCutLevel > 0)
			{
				// "Unsettled" has two causes and they read the same way unless they are told apart: streaming is
				// mid-move, or the memory guard is deliberately holding the set below what the windows demand.
				// The first is a reason to re-run, the second is a reason to look at the machine.
				UE_LOG(LogVoxelTerrain, Error,
					TEXT("  the streaming memory guard is engaged (cut level %d, streaming MaxLOD %d, radius cut %d): part of this set is not streamed by decision, so the verdict covers the reduced set and not the one the properties ask for - see VoxelTerrain.MemoryStats and VoxelTerrain.MemoryReserve."),
					GuardCutLevel, GuardActiveMaxLOD, GuardRadiusCut);
			}
		}

		UE_LOG(LogVoxelTerrain, Error, TEXT("  first problem edge midpoint at (%.1f, %.1f, %.1f)"),
			FirstProblemPos.X, FirstProblemPos.Y, FirstProblemPos.Z);

		TArray<TPair<FChunkKey, int32>> Sorted;
		Sorted.Reserve(ProblemChunks.Num());
		for (const auto& P : ProblemChunks) Sorted.Add(P);
		Sorted.Sort([](const TPair<FChunkKey, int32>& A, const TPair<FChunkKey, int32>& B)
			{
				return A.Value > B.Value;
			});

		// Which triangles actually touch the reported edges. A crack shows one triangle, an
		// overlap shows several, and identical triangles mean the same cell was meshed twice.
		// Records are self-contained (positions copied out) so nothing has to be looked up again.
		if (MaxDetailReports > 0 && Detailed.Num() > 0)
		{
			struct FTriRef
			{
				FChunkKey Chunk;
				int32     Tri = 0;
				FVector3f V[3];
				int32     Next = -1;
			};

			TArray<FTriRef> Refs;
			TMap<FEdgeKey, int32> UserHead;
			for (const auto& P : Detailed) UserHead.Add(P.Key, -1);

			for (const auto& ChunkPair : ChunkMeshes)
			{
				if (ChunkPair.Key.LOD > MaxLODToCheck) continue;
				if (!ChunkPair.Value.IsValid()) continue;

				const FVoxelMeshData& Mesh = *ChunkPair.Value;
				const int32 NumTris = Mesh.Indices.Num() / 3;

				for (int32 t = 0; t < NumTris; ++t)
				{
					const int32 Idx[3] = { Mesh.Indices[t * 3], Mesh.Indices[t * 3 + 1], Mesh.Indices[t * 3 + 2] };
					if (!Mesh.Positions.IsValidIndex(Idx[0]) || !Mesh.Positions.IsValidIndex(Idx[1])
						|| !Mesh.Positions.IsValidIndex(Idx[2])) continue;

					const FQuantizedPos P[3] = { Quantize(Mesh.Positions[Idx[0]]), Quantize(Mesh.Positions[Idx[1]]), Quantize(Mesh.Positions[Idx[2]]) };
					if (P[0] == P[1] || P[1] == P[2] || P[0] == P[2]) continue;

					const int32 Loop[3][2] = { { 0, 1 }, { 1, 2 }, { 2, 0 } };
					for (int32 e = 0; e < 3; ++e)
					{
						const FQuantizedPos& PA = P[Loop[e][0]];
						const FQuantizedPos& PB = P[Loop[e][1]];

						const bool bForward = (PA.X < PB.X)
							|| (PA.X == PB.X && PA.Y < PB.Y)
							|| (PA.X == PB.X && PA.Y == PB.Y && PA.Z <= PB.Z);

						FEdgeKey Key;
						Key.A = bForward ? PA : PB;
						Key.B = bForward ? PB : PA;

						int32* Head = UserHead.Find(Key);
						if (!Head) continue;

						FTriRef Ref;
						Ref.Chunk = ChunkPair.Key;
						Ref.Tri = t;
						Ref.V[0] = Mesh.Positions[Idx[0]];
						Ref.V[1] = Mesh.Positions[Idx[1]];
						Ref.V[2] = Mesh.Positions[Idx[2]];
						Ref.Next = *Head;
						*Head = Refs.Num();
						Refs.Add(Ref);
					}
				}
			}

			UE_LOG(LogVoxelTerrain, Error, TEXT("  detail dump for %d problem edge(s):"), Detailed.Num());

			for (const auto& P : Detailed)
			{
				const FVector Pa = UnQuantize(P.Key.A);
				const FVector Pb = UnQuantize(P.Key.B);

				int32 NumUsers = 0;
				for (int32 It = UserHead.Contains(P.Key) ? UserHead[P.Key] : -1; It >= 0; It = Refs[It].Next) ++NumUsers;

				UE_LOG(LogVoxelTerrain, Error,
					TEXT("    edge (%.4f, %.4f, %.4f) - (%.4f, %.4f, %.4f): used %d time(s), direction sum %d, %d triangle(s) listed"),
					Pa.X, Pa.Y, Pa.Z, Pb.X, Pb.Y, Pb.Z, P.Value.Count, P.Value.DirectionSum, NumUsers);

				for (int32 It = UserHead.Contains(P.Key) ? UserHead[P.Key] : -1; It >= 0; It = Refs[It].Next)
				{
					const FTriRef& R = Refs[It];
					const float Area = FVector3f::CrossProduct(R.V[1] - R.V[0], R.V[2] - R.V[0]).Size() * 0.5f;

					UE_LOG(LogVoxelTerrain, Error,
						TEXT("      chunk (%d, %d, %d) LOD%d tri %d: (%.4f, %.4f, %.4f) (%.4f, %.4f, %.4f) (%.4f, %.4f, %.4f) area=%.4f"),
						R.Chunk.X, R.Chunk.Y, R.Chunk.Z, R.Chunk.LOD, R.Tri,
						R.V[0].X, R.V[0].Y, R.V[0].Z, R.V[1].X, R.V[1].Y, R.V[1].Z,
						R.V[2].X, R.V[2].Y, R.V[2].Z, Area);
				}
			}
		}

		// The shape of the fault, not only its worst entries: a handful of chunks holding most of the problem
		// edges is one seam rule going wrong in one place, the same total spread over thousands of chunks is a
		// rule going wrong everywhere, and the top-10 list alone reads the same either way.
		int32 ProblemHist[4] = { 0, 0, 0, 0 };
		for (const TPair<FChunkKey, int32>& P : Sorted)
		{
			if (P.Value == 1) ++ProblemHist[0];
			else if (P.Value <= 10) ++ProblemHist[1];
			else if (P.Value <= 100) ++ProblemHist[2];
			else ++ProblemHist[3];
		}
		UE_LOG(LogVoxelTerrain, Error, TEXT("  problem edges per chunk: 1=%d  2-10=%d  11-100=%d  >100=%d"),
			ProblemHist[0], ProblemHist[1], ProblemHist[2], ProblemHist[3]);

		const int32 Show = FMath::Min(10, Sorted.Num());
		UE_LOG(LogVoxelTerrain, Error, TEXT("  problem chunks: %d (showing %d)"), Sorted.Num(), Show);
		for (int32 i = 0; i < Show; ++i)
		{
			const FChunkKey& K = Sorted[i].Key;
			const double ChunkWorld = VoxelLOD::ChunkWorldSize(K.LOD);
			UE_LOG(LogVoxelTerrain, Error,
				TEXT("    chunk (%d, %d, %d) LOD%d: %d problem edges, world origin (%.0f, %.0f, %.0f), mask=%d"),
				K.X, K.Y, K.Z, K.LOD, Sorted[i].Value,
				(double)K.X * ChunkWorld, (double)K.Y * ChunkWorld, (double)K.Z * ChunkWorld,
				ChunkTransitionMasks.Contains(K) ? (int32)ChunkTransitionMasks[K] : -1);
		}
	}

	return Problems;
}

// Console entry so the check can be run in a live game or editor session:
//   VoxelTerrain.SelfTest
// ============================================================================
// RunVolumeOverlapCheck
//
// Structural duplicate test that does not look at triangles at all: a resident chunk must never
// share volume with a resident chunk of a finer LOD. With windows aligned to 2, a coarse chunk is
// either fully inside a finer window (then it is dropped) or fully outside it, so *any* finer
// resident descendant inside a coarse chunk's volume means the same ground is meshed twice - which
// is exactly what "LOD1 and LOD2 look overlapped" looks like from the outside.
// ============================================================================
int32 UVoxelTerrainComponent::RunVolumeOverlapCheck() const
{
	int32 FullyRedundant = 0;
	int32 PartialOverlap = 0;
	int32 StuckUnderFinerWindow = 0;

	TArray<FChunkKey> Examples;
	const int32 MaxExamples = 10;

		// Is this chunk inside the LOD window that wants it (with the one chunk of slack the unload rule
	// allows)? Naming a duplicate finer chunk is only half the story - whether its own window still
	// wants it says whether the duplicate is settling residue or a request that should never have happened.
	auto InOwnWindow = [&](const FChunkKey& Key) -> bool
	{
		const int32 L = FMath::Clamp(Key.LOD, 0, VoxelLOD::MaxLOD);
		if (L >= CachedWindows.Num()) return false;
		const VoxelLOD::FLODWindow& W = CachedWindows[L];
		for (int32 a = 0; a < 3; ++a)
		{
			const int32 Idx = VoxelLOD::AxisIndex(Key, a);
			if (Idx < W.Lo[a] - 1 || Idx >= W.Hi[a] + 1) return false;
		}
		return true;
	};

	auto DescribeFinerInside = [&](const FChunkKey& Coarse) -> FString
	{
		FString List;
		int32 Listed = 0;
		for (int32 bit = 0; bit < 8 && Listed < 4; ++bit)
		{
			const FChunkKey Child(
				Coarse.X * 2 + (bit & 1),
				Coarse.Y * 2 + ((bit >> 1) & 1),
				Coarse.Z * 2 + ((bit >> 2) & 1),
				Coarse.LOD - 1);

			if (!ChunkMeshes.Contains(Child)) continue;
			++Listed;
			List += FString::Printf(TEXT(" (%d, %d, %d) LOD%d%s"),
				Child.X, Child.Y, Child.Z, Child.LOD,
				InOwnWindow(Child) ? TEXT(" in-window") : TEXT(" OUTSIDE-its-window"));
		}
		return List;
	};

	auto ResidentFinerInside = [&](const FChunkKey& Coarse) -> int32
	{
		for (int32 ChildLOD = Coarse.LOD - 1; ChildLOD >= 0; --ChildLOD)
		{
			const int32 F = 1 << (Coarse.LOD - ChildLOD);
			int32 Found = 0;

			for (int32 dx = 0; dx < F; ++dx)
			{
				for (int32 dy = 0; dy < F; ++dy)
				{
					for (int32 dz = 0; dz < F; ++dz)
					{
						if (ChunkMeshes.Contains(FChunkKey(Coarse.X * F + dx, Coarse.Y * F + dy, Coarse.Z * F + dz, ChildLOD)))
						{
							++Found;
						}
					}
				}
			}

			if (Found > 0) return Found;
		}

		return 0;
	};

	auto DirectChildrenResident = [&](const FChunkKey& Coarse) -> int32
	{
		int32 Found = 0;
		for (int32 bit = 0; bit < 8; ++bit)
		{
			const FChunkKey Child(
				Coarse.X * 2 + (bit & 1),
				Coarse.Y * 2 + ((bit >> 1) & 1),
				Coarse.Z * 2 + ((bit >> 2) & 1),
				Coarse.LOD - 1);

			if (ChunkMeshes.Contains(Child)) ++Found;
		}
		return Found;
	};

	for (const auto& Pair : ChunkMeshes)
	{
		const FChunkKey& Key = Pair.Key;
		if (Key.LOD <= 0) continue;

		const int32 Children = DirectChildrenResident(Key);
		const int32 FinerInside = (Children > 0) ? Children : ResidentFinerInside(Key);

		if (FinerInside > 0)
		{
			if (Children == 8) ++FullyRedundant;
			else ++PartialOverlap;

			if (Examples.Num() < MaxExamples) Examples.Add(Key);

			UE_LOG(LogVoxelTerrain, Error,
				TEXT("Overlap: chunk (%d, %d, %d) LOD%d also meshed by %d finer resident chunk(s), mask=%d, finer:%s"),
				Key.X, Key.Y, Key.Z, Key.LOD, FinerInside, ChunkTransitionMasks.Contains(Key) ? ChunkTransitionMasks[Key] : 0,
				*DescribeFinerInside(Key));
		}
		else if (CachedWindows.Num() > 0 && VoxelLOD::IsCoveredByFiner(Key, CachedWindows))
		{
			// Inside a finer window but unable to be dropped because its finer children never
			// arrived: such a chunk can never be unloaded, so it stays as a duplicate forever.
			++StuckUnderFinerWindow;

			if (Examples.Num() < MaxExamples) Examples.Add(Key);

			UE_LOG(LogVoxelTerrain, Error,
				TEXT("Overlap: chunk (%d, %d, %d) LOD%d is covered by a finer window but its finer children are missing (children resident=%d)"),
				Key.X, Key.Y, Key.Z, Key.LOD, DirectChildrenResident(Key));
		}
	}

	const int32 Total = FullyRedundant + PartialOverlap + StuckUnderFinerWindow;

	if (Total > 0)
	{
		UE_LOG(LogVoxelTerrain, Error,
			TEXT("Volume overlap: fully redundant=%d, partially overlapped=%d, stuck under finer window=%d (resident chunks=%d) -> RESULT OVERLAP"),
			FullyRedundant, PartialOverlap, StuckUnderFinerWindow, ChunkMeshes.Num());
	}
	else
	{
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("Volume overlap: none (resident chunks=%d) -> RESULT CLEAN"),
			ChunkMeshes.Num());
	}

	return Total;
}

// ============================================================================
// Shading quality pass (VoxelTerrain.NormalCheck)
//
// A watertight mesh can still shade badly: the watertight test proves that triangles meet, it
// says nothing about whether the normal stored at each vertex agrees with the triangles that use
// it. These are the numbers that correlate with what a stripe / band pattern on screen is made of.
// ============================================================================
namespace
{
    /** Fingerprint of a finite difference of clamped int8 densities: components land on 0, 1 or 1/sqrt(3). */
    FORCEINLINE bool IsLatticeAlignedComponent(double C)
    {
        const double A = FMath::Abs(C);
        return (A < 1e-3) || (FMath::Abs(A - 1.0) < 1e-3) || (FMath::Abs(A - 0.5773502692) < 1e-3);
    }

    FORCEINLINE double AngleBetweenDegrees(const FVector& A, const FVector& B)
    {
        const double D = FMath::Clamp(FVector::DotProduct(A, B), -1.0, 1.0);
        return FMath::RadiansToDegrees(FMath::Acos(D));
    }
}

void UVoxelTerrainComponent::RunNormalCheck(int32 MaxLODToCheck, int32 MaxDetailReports) const
{
	MaxLODToCheck = FMath::Clamp(MaxLODToCheck, 0, VoxelLOD::MaxLOD);
	MaxDetailReports = FMath::Clamp(MaxDetailReports, 0, 64);

	const int32 MaxL = VoxelLOD::MaxLOD;

	int64 NumChunks[8] = { 0 }, NumVerts[8] = { 0 }, NumTris[8] = { 0 };
	// Stored normal vs the geometry that uses it.
	int64 VertBucket[8][4] = { { 0 } };        // <5, <15, <30, >=30 degrees
	int64 GeometryExact[8] = { 0 };            // stored normal == its own face average (< 0.01 deg)
	int64 UpFallback[8] = { 0 };               // stored normal exactly (0,0,1): never touched by a pass
	int64 ChunksAllExact[8] = { 0 };           // chunks whose every vertex is geometry exact
	int64 ChunksNoExact[8] = { 0 };            // chunks whose first vertex already disagrees
	int32 NoneExactSamples[8] = { 0 };         // how many of those chunks got a printed sample
	int64 AlignedNormal[8] = { 0 };            // lattice aligned components (quantised gradient)
	// Across mesh edges: geometry flatness against the step in the normal field.
	int64 FlatEdge[8][3] = { { 0 } };          // faces within 5 deg: normal step <5, <15, >=15 deg
	int64 CreaseEdge[8] = { 0 };               // faces further apart than 5 deg (real geometry)
	// The same shared edges seen the other way round: how big the step in the *stored* field is at an
	// edge that the geometry says is flat is only one of the two questions. This one asks how big the
	// steps in the geometry itself are, which is the only question FlatFaceNormal can answer (see the
	// census in the loop below) and the one that says what a faceted world actually looks like.
	int64 SharedEdge[8] = { 0 };               // geometrically shared edges the census could pair
	int64 DihedralBucket[8][3] = { { 0 } };    // <5, 5-15, >=15 deg between the two faces at a shared edge
	double SumDihedral[8] = { 0.0 };
	double SumVertAngle[8] = { 0.0 }, SumFlatJump[8] = { 0.0 };
	int64 FlatEdgeTotal[8] = { 0 };
	// Slope census. CalculateVegetationForChunk drops a vertex whose stored normal has
	// Normals[i].Z <= 0.5f (a surface tilted more than 60 degrees from flat), so what that filter
	// acts on is the stored normal field, not the geometry. Counting both together is the only way
	// to see whether a change of normal source moves the vegetation line.
	int64 SlopeReject[8] = { 0 };   // stored normal Z <= 0.5  (more than 60 deg from flat)
	int64 SlopeSteep[8] = { 0 };    // stored normal Z <= 0.25 (more than 75 deg from flat)
	int64 SlopeDown[8] = { 0 };     // stored normal Z <= 0    (facing down or sideways)

	struct FReport
	{
		double Flatness = 0.0;
		double Jump = 0.0;
		double VertAngle = 0.0;
		FChunkKey Key;
		FVector At = FVector::ZeroVector;
	};
	TArray<FReport> Worst;

	TArray<FVector> Accum;
	TArray<FVector> FaceNormal;

	// The edge census below pairs triangles by the bit pattern of the vertex positions they share, keyed
	// through FVertexPosKey / FEdgePosKey (file scope, with the watertight edge keys, because MSVC will not
	// resolve a friend GetTypeHash between two local classes).
	TArray<FVertexPosKey> VPos;
	TMap<FEdgePosKey, int32> EdgeFirst;

	for (const auto& Pair : ChunkMeshes)
	{
		if (Pair.Key.LOD > MaxLODToCheck) continue;
		if (!Pair.Value.IsValid()) continue;

		const FVoxelMeshData& M = *Pair.Value;
		const int32 NumV = M.Positions.Num();
		const int32 NumI = M.Indices.Num();
		if (NumV < 3 || NumI < 3 || M.Normals.Num() != NumV) continue;

		const int32 L = FMath::Clamp(Pair.Key.LOD, 0, MaxL);
		++NumChunks[L];
		NumVerts[L] += NumV;
		NumTris[L] += NumI / 3;

		const FVector3f* Pos = M.Positions.GetData();
		const FVector3f* Nrm = M.Normals.GetData();
		const uint32* Idx = M.Indices.GetData();

		const int32 NumT = NumI / 3;
		// Init, not SetNumZeroed: SetNumZeroed only zeroes the elements it *adds*, so a chunk that is
		// smaller than the previous one would inherit that chunk's accumulator and be measured against
		// somebody else's geometry.
		Accum.Init(FVector::ZeroVector, NumV);
		FaceNormal.SetNumUninitialized(NumT);

		int64 ChunkExactCount = 0;
		struct FSample { int32 V; FVector Stored; FVector Geo; double Ang; };
		TArray<FSample> Samples;

		for (int32 t = 0; t < NumT; ++t)
		{
			const int32 i0 = (int32)Idx[t * 3 + 0];
			const int32 i1 = (int32)Idx[t * 3 + 1];
			const int32 i2 = (int32)Idx[t * 3 + 2];
			if (i0 < 0 || i1 < 0 || i2 < 0 || i0 >= NumV || i1 >= NumV || i2 >= NumV) continue;

			const FVector P0(Pos[i0]);
			const FVector P1(Pos[i1]);
			const FVector P2(Pos[i2]);

			// Same winding the meshers emit. Every generation path writes the front side of the
			// surface - (I0, I2, I1) in the regular mesher, flipped by the table bit in the transition
			// one - and the density is negative inside the solid, so the outward plane normal of that
			// triangle is Cross(P2 - P0, P1 - P0). Cross(P1 - P0, P2 - P0) points *into* the solid and
			// makes even a perfectly consistent mesh read as reversed: it is why the density-gradient
			// normals reported a mean of 139.8 degrees here while the surface itself looked fine.
			FVector Face = FVector::CrossProduct(P2 - P0, P1 - P0);
			const double Area2 = Face.Size();
			if (Area2 < 1e-9)
			{
				FaceNormal[t] = FVector::ZeroVector;
				continue;
			}
			Face /= Area2;                    // unit face normal
			FaceNormal[t] = Face;

			Accum[i0] += Face * Area2;      // area weighted, so a sliver cannot outvote a real triangle
			Accum[i1] += Face * Area2;
			Accum[i2] += Face * Area2;
		}

		// ---------------- vertex normal vs its own geometry ----------------
		for (int32 v = 0; v < NumV; ++v)
		{
			FVector Geo = Accum[v];
			if (Geo.SizeSquared() < 1e-12) continue;
			Geo.Normalize();

			FVector N(Nrm[v]);
			if (N.SizeSquared() < 1e-12) continue;
			N.Normalize();

			const double Ang = AngleBetweenDegrees(N, Geo);
			SumVertAngle[L] += Ang;

			if (Ang < 0.01)
			{
				++GeometryExact[L];
				++ChunkExactCount;
			}
			else if (Ang >= 30.0 && Samples.Num() < 3)
			{
				Samples.Add({ v, N, Geo, Ang });
			}
			if (N.X == 0.0 && N.Y == 0.0 && N.Z == 1.0) ++UpFallback[L];

			if (N.Z <= 0.5) ++SlopeReject[L];
			if (N.Z <= 0.25) ++SlopeSteep[L];
			if (N.Z <= 0.0) ++SlopeDown[L];

			if (Ang < 5.0) ++VertBucket[L][0];
			else if (Ang < 15.0) ++VertBucket[L][1];
			else if (Ang < 30.0) ++VertBucket[L][2];
			else ++VertBucket[L][3];

			if (IsLatticeAlignedComponent(N.X) && IsLatticeAlignedComponent(N.Y) && IsLatticeAlignedComponent(N.Z))
			{
				++AlignedNormal[L];
			}
		}

		// ---------------- across edges: flat geometry, stepping normals ----------------
		//
		// The census pairs the two triangles that meet at one edge, and it has to keep working for every
		// normal source. Keying the pair on vertex *indices* only pairs triangles that share a vertex
		// *slot*: true for the shared-vertex sources (FaceNormal, DensityGradient), never true for
		// FlatFaceNormal, which gives every triangle its own three vertices (3.00 verts/tri instead of
		// 0.51). Every per-LOD line then read "flat edges=0 ... surface steps=0 / 0 (0.00 %)" on a world
		// whose own watertight pass had just counted 13 555 247 shared edges
		// (Saved/Logs/World_g5_m1.log) - a column that is empty because the metric cannot see its input is
		// worse than no column, because it reads as "no shading step anywhere".
		//
		// Keying on the position, bit for bit, is the mode-independent version: two triangles that meet at
		// a point hold the same FVector3f there, and unsharing faces does not change that - the copies are
		// copies of the same floats. It is also the stricter test: an edge that is shared in geometry but
		// not bitwise identical falls out as two half edges, which is what RunWatertightCheck would call a
		// crack.
		VPos.SetNum(NumV);
		for (int32 v = 0; v < NumV; ++v) VPos[v] = FVertexPosKey::From(Pos[v]);

		EdgeFirst.Empty(NumT * 3);
		for (int32 t = 0; t < NumT; ++t)
		{
			if (FaceNormal[t].SizeSquared() < 0.5) continue;

			for (int32 e = 0; e < 3; ++e)
			{
				const int32 a = (int32)Idx[t * 3 + e];
				const int32 b = (int32)Idx[t * 3 + (e + 1) % 3];
				if (a < 0 || b < 0 || a >= NumV || b >= NumV) continue;

				const FVertexPosKey& KA = VPos[a];
				const FVertexPosKey& KB = VPos[b];
				if (KA == KB) continue; // zero-length edge: there is no pair of faces to compare

				FEdgePosKey Key;
				Key.A = KA < KB ? KA : KB;
				Key.B = KA < KB ? KB : KA;

				if (int32* Other = EdgeFirst.Find(Key))
				{
					const int32 t2 = *Other;
					if (t2 < 0 || t2 >= NumT || FaceNormal[t2].SizeSquared() < 0.5) continue;

					const double Dihedral = AngleBetweenDegrees(FaceNormal[t], FaceNormal[t2]);
					const double JumpA = AngleBetweenDegrees(FVector(Nrm[a]), FVector(Nrm[b]));

					++SharedEdge[L];
					SumDihedral[L] += Dihedral;
					if (Dihedral < 5.0) ++DihedralBucket[L][0];
					else if (Dihedral < 15.0) ++DihedralBucket[L][1];
					else ++DihedralBucket[L][2];

					if (Dihedral <= 5.0)
					{
						++FlatEdgeTotal[L];
						SumFlatJump[L] += JumpA;
						if (JumpA < 5.0) ++FlatEdge[L][0];
						else if (JumpA < 15.0) ++FlatEdge[L][1];
						else ++FlatEdge[L][2];

						if (MaxDetailReports > 0 && Worst.Num() < MaxDetailReports * 8)
						{
							FReport R;
							R.Flatness = Dihedral;
							R.Jump = JumpA;
							R.Key = Pair.Key;
							R.At = (FVector(Pos[a]) + FVector(Pos[b])) * 0.5;
							Worst.Add(R);
						}
					}
					else
					{
						++CreaseEdge[L];
					}

					EdgeFirst.Remove(Key);
				}
				else
				{
					EdgeFirst.Add(Key, t);
				}
			}
		}
		// Per chunk, because a chunk the geometry pass never touched and a chunk it covered
		// partially both look like an average disagreement in the per-LOD numbers above.
		if (ChunkExactCount == NumV)
		{
			++ChunksAllExact[L];
		}
		else if (ChunkExactCount == 0)
		{
			++ChunksNoExact[L];
			if (NoneExactSamples[L] < 3)
			{
				++NoneExactSamples[L];
				for (const FSample& S : Samples)
				{
					UE_LOG(LogVoxelTerrain, Display,
						TEXT("  unexact chunk (%d, %d, %d) LOD%d vert %d: stored (%.4f, %.4f, %.4f)  face average (%.4f, %.4f, %.4f)  %.1f deg"),
						Pair.Key.X, Pair.Key.Y, Pair.Key.Z, Pair.Key.LOD, S.V,
						S.Stored.X, S.Stored.Y, S.Stored.Z, S.Geo.X, S.Geo.Y, S.Geo.Z, S.Ang);
				}
			}
		}
	}

	int64 TotalFlat = 0, TotalBadFlat = 0, TotalAligned = 0;
	int64 ChunksNoExactTotal = 0;
	for (int32 L = 0; L <= MaxLODToCheck; ++L) ChunksNoExactTotal += ChunksNoExact[L];
	Worst.Sort([](const FReport& A, const FReport& B) { return A.Jump < B.Jump; });
	for (int32 L = 0; L <= MaxLODToCheck; ++L)
	{
		if (NumChunks[L] == 0) continue;

		const double MeanVert = NumVerts[L] ? SumVertAngle[L] / (double)NumVerts[L] : 0.0;
		const double MeanJump = FlatEdgeTotal[L] ? SumFlatJump[L] / (double)FlatEdgeTotal[L] : 0.0;

		TotalFlat += FlatEdgeTotal[L];
		TotalBadFlat += FlatEdge[L][2];
		TotalAligned += AlignedNormal[L];

		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck LOD%d: chunks=%lld verts=%lld tris=%lld | normal-vs-geometry mean=%.2f deg  <5=%lld  5-15=%lld  15-30=%lld  >=30=%lld"),
			L, NumChunks[L], NumVerts[L], NumTris[L], MeanVert,
			VertBucket[L][0], VertBucket[L][1], VertBucket[L][2], VertBucket[L][3]);

		// Tells the two failure modes apart: a normal that equals its own face average means the
		// geometry pass ran on this chunk; an untouched (0,0,1) means no pass reached it at all.
		// The per-chunk split matters because "the pass does not run" and "the pass only covers part
		// of the mesh" look identical in a per-LOD average.
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck LOD%d: geometry-exact normals=%lld  untouched up-vector normals=%lld  chunks fully exact=%lld  chunks with no exact normal=%lld  (normal source = %d: 0 face, 1 flat face, 2 density gradient)"),
			L, GeometryExact[L], UpFallback[L], ChunksAllExact[L], ChunksNoExact[L],
			(int32)FTransvoxelMesher::GetNormalSource());

		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck LOD%d: flat edges=%lld (step <5=%lld  5-15=%lld  >=15=%lld) mean step=%.2f deg  real creases=%lld  lattice-aligned normals=%lld"),
			L, FlatEdgeTotal[L], FlatEdge[L][0], FlatEdge[L][1], FlatEdge[L][2], MeanJump,
			CreaseEdge[L], AlignedNormal[L]);

		// The same shared edges measured on the geometry instead of on the stored field. This is the column
		// that survives every normal source, and the one a faceted world has to be judged on.
		const double MeanDihedral = SharedEdge[L] ? SumDihedral[L] / (double)SharedEdge[L] : 0.0;
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck LOD%d: shared edges (keyed on position bits)=%lld  dihedral <5=%lld  5-15=%lld  >=15=%lld  mean=%.2f deg"),
			L, SharedEdge[L], DihedralBucket[L][0], DihedralBucket[L][1], DihedralBucket[L][2], MeanDihedral);

		// What the vegetation slope filter (Normals[i].Z <= 0.5f) would drop on this LOD. The
		// vegetation pipeline is not wired up yet (DispatchVegetationTask is still commented out at
		// its call site), so this measures the input the filter will get, not a shipping behaviour.
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck LOD%d: slope census of stored normals: rejected Z<=0.5=%lld (%.2f%%)  Z<=0.25=%lld  Z<=0=%lld"),
			L, SlopeReject[L], NumVerts[L] ? 100.0 * (double)SlopeReject[L] / (double)NumVerts[L] : 0.0,
			SlopeSteep[L], SlopeDown[L]);
	}

	const double BadRatio = TotalFlat ? (100.0 * (double)TotalBadFlat / (double)TotalFlat) : 0.0;

	// Two different things, and only the first one is a normal bug:
	//   - a stored normal that disagrees with the triangles using it: fixable, and what the
	//     density gradient used to do (about 40 deg off even on a plane);
	//   - a vertex-normal step across an edge whose two faces are coplanar: at voxel scale the
	//     surface is a staircase, so the fan of triangles around one vertex and around its neighbour
	//     are simply different fans. No normal source removes that; only a coarser mesh does.
	// The old verdict called the second one BANDED with a 1 % limit that no normal source can reach
	// (6.63 % for the gradient, 4.45 % for face normals), which hid the improvement.
	int64 TotalVerts = 0, TotalExact = 0;
	double TotalAngle = 0.0;
	for (int32 L = 0; L <= MaxLODToCheck; ++L)
	{
		TotalVerts += NumVerts[L];
		TotalExact += GeometryExact[L];
		TotalAngle += SumVertAngle[L];
	}
	const double MeanAll = TotalVerts ? TotalAngle / (double)TotalVerts : 0.0;
	const double ExactRatio = TotalVerts ? (100.0 * (double)TotalExact / (double)TotalVerts) : 0.0;
	const bool bGeometryTrue = (MeanAll <= 1.0) && (ChunksNoExactTotal == 0);

	UE_LOG(LogVoxelTerrain, Display,
		TEXT("NormalCheck summary: stored normals vs geometry mean=%.3f deg, %.2f %% of vertices equal their own face average, %lld chunks never touched; surface steps (coplanar faces, >=15 deg normal step)=%lld / %lld (%.2f %%); lattice-aligned normals=%lld -> RESULT %s"),
		MeanAll, ExactRatio, ChunksNoExactTotal, TotalBadFlat, TotalFlat, BadRatio, TotalAligned,
		bGeometryTrue ? TEXT("NORMALS ARE GEOMETRY-TRUE") : TEXT("NORMALS DO NOT MATCH GEOMETRY"));

	// Which of the two edge columns means what, in the mode that produced them. Printed because both
	// numbers look like "0 problems" from a distance and only one of them is a measurement:
	//   - the stored-normal step across a coplanar edge needs the two faces to *share* the vertex the step
	//     is read from, which is true for FaceNormal and DensityGradient;
	//   - FlatFaceNormal writes one normal per face and gives each face its own three vertices, so both
	//     ends of an edge hold the same number and that step is 0 by construction - not "no steps", "not
	//     measurable this way". What this mode does to the shading shows up in the dihedral column of the
	//     shared-edge census instead.
	{
		int64 TotalShared = 0, TotalSteep = 0;
		for (int32 L = 0; L <= MaxLODToCheck; ++L)
		{
			TotalShared += SharedEdge[L];
			TotalSteep += DihedralBucket[L][2];
		}
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck: shared geometric edges=%lld, of which the two faces differ by >=15 deg=%lld (%.2f %%) - the shading steps of normal source %d; the stored-normal step column above is %s"),
			TotalShared, TotalSteep, TotalShared ? 100.0 * (double)TotalSteep / (double)TotalShared : 0.0,
			(int32)FTransvoxelMesher::GetNormalSource(),
			FTransvoxelMesher::GetNormalSource() == EVoxelNormalSource::FlatFaceNormal
				? TEXT("0 by construction in this mode: one normal per face, so both ends of an edge hold the same number")
				: TEXT("measurable here, because the two faces share the vertex it is read from"));
	}

	// Resident cost of everything the check just walked over, so a mode change (a normal source that
	// duplicates vertices, a wider LOD window) can be read straight off the same log line pair instead of
	// only showing up later as an allocation failure.
	{
		const auto Mem = FPlatformMemory::GetStats();
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("NormalCheck memory: resident meshes=%d  verts=%lld  used %.2f GiB physical, peak %.2f GiB virtual, available %.2f GiB virtual"),
			ChunkMeshes.Num(), TotalVerts,
			(double)Mem.UsedPhysical / (1024.0 * 1024.0 * 1024.0),
			(double)Mem.PeakUsedVirtual / (1024.0 * 1024.0 * 1024.0),
			(double)Mem.AvailableVirtual / (1024.0 * 1024.0 * 1024.0));
	}

	for (int32 i = Worst.Num() - 1; i >= 0 && i >= Worst.Num() - 12; --i)
	{
		const FReport& R = Worst[i];
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("  band edge at (%.1f, %.1f, %.1f) chunk (%d, %d, %d) LOD%d: faces %.2f deg apart, normals %.2f deg apart"),
			R.At.X, R.At.Y, R.At.Z, R.Key.X, R.Key.Y, R.Key.Z, R.Key.LOD, R.Flatness, R.Jump);
	}
}

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainNormalCheckCmd(
    TEXT("VoxelTerrain.NormalCheck"),
    TEXT("VoxelTerrain.NormalCheck [maxLod] [detail] : measure how well the stored vertex normals agree with the mesh."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            const int32 MaxLod = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, VoxelLOD::MaxLOD)
                : VoxelLOD::MaxLOD;
            const int32 Detail = Args.Num() > 1 ? FMath::Clamp(FCString::Atoi(*Args[1]), 0, 64) : 8;
            Comp->RunNormalCheck(MaxLod, Detail);
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.NormalCheck: no UVoxelTerrainComponent instance in this world."));
        }
    }));

// ============================================================
// VoxelTerrain.SeamCheck [maxLod] [detail]
//
// NormalCheck walks one chunk at a time and rebuilds its edge map per chunk, so every number it
// prints is *inside* a mesh. That is the wrong scope for the transition band: the hard line the eye
// catches runs along a mesh boundary, where a coarse chunk's transition slab meets either its own
// regular cells (one chunk, one position written into two vertex slots, two normals) or the finer
// chunk on the far side of the interface plane (two chunks, two normals). Neither is visible to a
// per-chunk census.
//
// Two censuses, both keyed on the bit pattern of the stored positions - the same identity the
// watertight contract uses, for the same reason: a position two meshes are supposed to share is one
// rounding of one double written by both sides, so equal bits means "the same vertex" and a
// one-ulp difference is exactly a crack.
//
//   Vertex census - every position that occurs more than once, paired with its first occurrence.
//   The angle between the two stored normals is the shading step at that point. Which pair of
//   owners the two occurrences have decides the category:
//     intra-chunk   both in one mesh: the regular boundary layer and this chunk's own transition
//                   slab writing the same position twice. This is the coarse side of the band, and
//                   where a lattice point was left at its primary position (Rule 4 did not scale
//                   it) it is the pinch line Continue.md counted: LOD1 8 640, LOD2 6 720.
//     same-LOD      two resident chunks of the same LOD across a plain face.
//     LOD interface a transition slab and the finer chunk across the interface plane.
//
//   Edge census - every triangle edge that occurs in two *different* meshes. The dihedral between
//   the two face normals is the geometric crease; the angle between the two stored normals at an
//   endpoint is the shading step. A normal pass can remove the second and cannot touch the first,
//   so the two are counted separately: that split is the difference between "the hard edge is the
//   shading" and "the hard edge is a real fold". RunNormalCheck already covers edges inside one
//   mesh, so those are skipped here rather than measured twice.
//
// Cost: one hash entry per resident vertex and one per unpaired triangle edge. This is a diagnostic
// for the console and the scripted regression; it never runs in a streaming tick.
// ============================================================

namespace
{
    /** Who owns the two sides of a shared position or shared edge. See the block comment above. */
    enum EVoxelSeamKind : int32
    {
        SeamIntraChunk = 0,
        SeamSameLod = 1,
        SeamLodInterface = 2,
        SeamKindCount = 3
    };

    FORCEINLINE const TCHAR* SeamKindName(int32 Kind)
    {
        switch (Kind)
        {
        case SeamIntraChunk:  return TEXT("intra-chunk regular<->slab");
        case SeamSameLod:     return TEXT("same-LOD chunk boundary");
        default:              return TEXT("LOD interface slab<->finer");
        }
    }

    /**
     * An angle distribution in 0.05 deg buckets up to 30 deg (anything wider lands in the last
     * bucket). mean / p50 / p90 / p99 / max all come out of the same 601 counters, which is what
     * lets the acceptance numbers (mean < 0.5, p99 < 2, the >=15 deg share < 0.1 %) be read off one
     * line without keeping an angle for every one of the ~2 million shared vertices.
     */
    struct FSeamAngleHistogram
    {
        static constexpr int32 Buckets = 601;         // 600 x 0.05 deg = 30 deg, plus one overflow
        static constexpr double Resolution = 0.05;

        int64 Count = 0;
        int64 Identical = 0;      // both sides hold bitwise the same normal: already one value
        int64 Pulled = 0;         // intra-chunk only: shared point on a pulled (half-res) plane
        int64 Primary = 0;        // intra-chunk only: shared point on the zero-thickness face plane
        int64 Wide[4] = { 0, 0, 0, 0 };   // <1, 1-5, 5-15, >=15 deg
        int64 Hist[Buckets];
        double Sum = 0.0;
        double Max = 0.0;

        FSeamAngleHistogram() { FMemory::Memzero(Hist, sizeof(Hist)); }

        /**
         * A bitwise identical pair counts as a step of exactly zero. The angle itself cannot say that:
         * acos of a float32 dot product of a vector with itself peaks at sqrt(1 - 1.19e-7), about 3.5e-4
         * radians or 0.02 degrees, and the quantiser rounds that up to 0.05. So anything that is NOT the
         * same number lands at 0.05 degrees or higher, which is what makes "max step < 0.01" a test for
         * identity rather than a tolerance.
         */
        void Add(double AngleDeg, bool bBitwiseIdentical)
        {
            if (bBitwiseIdentical)
            {
                AngleDeg = 0.0;
                ++Identical;
            }

            ++Count;
            Sum += AngleDeg;
            if (AngleDeg > Max) Max = AngleDeg;
            if (AngleDeg < 1.0)       ++Wide[0];
            else if (AngleDeg < 5.0)  ++Wide[1];
            else if (AngleDeg < 15.0) ++Wide[2];
            else                      ++Wide[3];

            int32 B = (int32)(AngleDeg / Resolution);
            if (B < 0) B = 0;
            if (B >= Buckets) B = Buckets - 1;
            ++Hist[B];
        }

        /** Smallest bucket edge that covers fraction P of the measurements (upper bound, +-0.05 deg). */
        double Percentile(double P) const
        {
            if (Count == 0) return 0.0;
            const double Target = (double)Count * P;
            int64 Run = 0;
            for (int32 B = 0; B < Buckets; ++B)
            {
                Run += Hist[B];
                if (Run >= Target) return (double)(B + 1) * Resolution;
            }
            return Max;
        }
    };

    /** Worst samples kept for the detail lines; the default TLess heap keeps the largest few. */
    struct FSeamSample
    {
        double StepDeg = 0.0;
        int32 LodA = 0, LodB = 0;
        FChunkKey KeyA, KeyB;
        FVector At = FVector::ZeroVector;
        FVector3f NormalA, NormalB;

        bool operator<(const FSeamSample& Other) const { return StepDeg < Other.StepDeg; }
    };

    /** One shared triangle edge between two meshes: geometric crease vs shading step. */
    struct FSeamEdgeStats
    {
        int64 Edges = 0;
        int64 SkippedDegenerate = 0;   // zero-area face on either side
        int64 FlatGeometry = 0;        // dihedral < 5 deg: no fold in the geometry at all
        int64 CreasedGeometry = 0;     // dihedral >= 15 deg: a real fold, no normal pass fixes it
        int64 FlatButStepping = 0;     // flat geometry, normals >= 15 deg apart: pure shading edge
        FSeamAngleHistogram Dihedral;
        FSeamAngleHistogram Step;
    };

    /**
     * Which plane of its own chunk a shared position sits on: a pulled half-resolution plane (the
     * slab has thickness there) or the primary chunk face plane (zero thickness, the pinch line).
     *
     * Positions are in the component's space, so this converts back to that chunk's LOD0 lattice
     * coordinates and tests the four planes per axis a shared vertex can lie on: 0 and
     * ChunkSize*Step (primary), TransitionWidthL0 and ChunkSize*Step - TransitionWidthL0 (pulled).
     *
     * The tolerance is the position rounding, not the arithmetic: a coarse lattice plane is an
     * exact multiple of VoxelSize on both sides of a seam (VoxelLOD::LatticeCrossPoint scales one
     * shared double once), and at the outer reach of the shipped window (~1e5 cm) a float32 is
     * ~1e-2 cm wide, i.e. ~1e-4 LOD0 voxels. 0.05 is two orders of magnitude inside the narrowest
     * gap between two candidate planes, which is one LOD0 voxel (LOD1 pulls by exactly one).
     */
    int32 ClassifySeamPlane(const FVector3f& P, const FIntVector& OriginL0, int32 LOD)
    {
        const int32 S = VoxelLOD::Step(LOD);
        const int32 N = VoxelConfig::ChunkSize;
        const int32 W = VoxelLOD::TransitionWidthL0(LOD);
        const double Coords[3] = { (double)P.X, (double)P.Y, (double)P.Z };

        bool bPulled = false, bPrimary = false;
        for (int32 a = 0; a < 3; ++a)
        {
            const double L0 = Coords[a] / (double)VoxelConfig::VoxelSize - (double)OriginL0[a];
            const double Cands[4] = { 0.0, (double)N * S, (double)W, (double)N * S - W };
            for (int32 c = 0; c < 4; ++c)
            {
                if (FMath::Abs(L0 - Cands[c]) > 0.05) continue;
                if (c >= 2) bPulled = true;
                else        bPrimary = true;
            }
        }
        if (bPulled) return 1;
        if (bPrimary) return 0;
        return -1;   // not on any plane this chunk can share a vertex on
    }
}

void UVoxelTerrainComponent::RunSeamCheck(int32 MaxLODToCheck, int32 MaxDetailReports) const
{
	MaxLODToCheck    = FMath::Clamp(MaxLODToCheck, 0, VoxelLOD::MaxLOD);
	MaxDetailReports = FMath::Clamp(MaxDetailReports, 0, 64);

	const int32 MaxL = VoxelLOD::MaxLOD;

	struct FSeamMesh
	{
		FChunkKey   Key;
		FIntVector  OriginL0;
		const FVoxelMeshData* M;
		int32 Lod;
	};

	TArray<FSeamMesh> Meshes;
	Meshes.Reserve(ChunkMeshes.Num());

	int64 TotalVerts = 0, TotalTris = 0;
	int64 LodChunks[VoxelLOD::MaxLOD + 1] = { 0 };
	int64 LodVerts[VoxelLOD::MaxLOD + 1] = { 0 };
	int64 LodTris[VoxelLOD::MaxLOD + 1] = { 0 };
	// How many resident meshes each normal source produced. A seam number measured on a set that
	// mixes sources is a measurement of the migration, not of the mesher, so the report says whether
	// the set it is reading is homogeneous.
	int64 SourceMeshes[8] = { 0 };

	for (const TPair<FChunkKey, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>>& Pair : ChunkMeshes)
	{
		if (Pair.Key.LOD > MaxLODToCheck || !Pair.Value.IsValid()) continue;

		const FVoxelMeshData& M = *Pair.Value;
		const int32 NumV = M.Positions.Num();
		const int32 NumI = M.Indices.Num();
		// A mesh without its own normals cannot be censused; BuildTransitionData's borrowed meshes
		// are the only case and they are never resident in ChunkMeshes.
		if (NumV < 3 || NumI < 3 || M.Normals.Num() != NumV) continue;

		const int32 L = FMath::Clamp(Pair.Key.LOD, 0, MaxL);
		FSeamMesh Entry;
		Entry.Key      = Pair.Key;
		Entry.M        = &M;
		Entry.Lod      = L;
		Entry.OriginL0 = VoxelLOD::L0OriginVector(Pair.Key);
		Meshes.Add(Entry);

		++LodChunks[L];
		LodVerts[L] += NumV;
		LodTris[L]  += NumI / 3;
		TotalVerts  += NumV;
		TotalTris   += NumI / 3;
		if (M.NormalSourceUsed < 8) ++SourceMeshes[M.NormalSourceUsed];
	}

	{
		FString SourceTally;
		for (int32 s = 0; s < 8; ++s)
		{
			if (SourceMeshes[s] > 0)
			{
				SourceTally += FString::Printf(TEXT(" source %d=%lld"), s, SourceMeshes[s]);
			}
		}
		const int32 CurSource = FMath::Clamp((int32)FTransvoxelMesher::GetNormalSource(), 0, 7);
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SeamCheck resident meshes by the normal source that made them:%s  [%s]"),
			*SourceTally,
			SourceMeshes[CurSource] == (int64)Meshes.Num()
				? TEXT("homogeneous: every resident mesh was made under the current settings")
				: TEXT("MIXED: some resident meshes were made under other settings - re-mesh before trusting this measurement"));
	}

	UE_LOG(LogVoxelTerrain, Display,
		TEXT("SeamCheck: %d resident meshes, %lld verts, %lld tris, LOD<=%d, normal source %d, weld method %d"),
		Meshes.Num(), TotalVerts, TotalTris, MaxLODToCheck,
		(int32)FTransvoxelMesher::GetNormalSource(), (int32)FTransvoxelMesher::GetNormalWeldMethod());

	if (Meshes.Num() == 0)
	{
		UE_LOG(LogVoxelTerrain, Warning, TEXT("SeamCheck: no resident meshes at these LODs, nothing to measure."));
		return;
	}

	TArray<FSeamAngleHistogram> VertexStats;
	VertexStats.Init(FSeamAngleHistogram(), (MaxL + 1) * SeamKindCount);

	TArray<FSeamEdgeStats> EdgeStats;
	EdgeStats.Init(FSeamEdgeStats(), (MaxL + 1) * SeamKindCount);

	// Shared positions and shared edges per pair of LODs: the LOD interface census has to be
	// attributable to the coarse/fine pair it belongs to, otherwise "the seam at LOD1<->LOD0" and
	// "the seam at LOD2<->LOD1" are the same number.
	int64 LodPairVerts[VoxelLOD::MaxLOD + 1][VoxelLOD::MaxLOD + 1][SeamKindCount] = { 0 };
	int64 LodPairEdges[VoxelLOD::MaxLOD + 1][VoxelLOD::MaxLOD + 1][SeamKindCount] = { 0 };

	TArray<FSeamSample> Worst[SeamKindCount];

	// ---------------- vertex census ----------------
	// Scoped so the map is destroyed before the edge census starts: both are large and the peak is
	// what the memory guard reacts to, not the sum of two capacities kept alive at once.
	int64 PositionsSeenTwice = 0;
	{
	struct FSeamHead { int32 Mesh; int32 Vertex; };

	TMap<FVertexPosKey, FSeamHead> Seen;
	Seen.Reserve((int32)FMath::Min<int64>(TotalVerts, MAX_int32));

	for (int32 mi = 0; mi < Meshes.Num(); ++mi)
	{
		const FSeamMesh& Sm = Meshes[mi];
		const int32 NumV = Sm.M->Positions.Num();
		const FVector3f* Pos = Sm.M->Positions.GetData();
		const FVector3f* Nrm = Sm.M->Normals.GetData();

		for (int32 v = 0; v < NumV; ++v)
		{
			const FVertexPosKey K = FVertexPosKey::From(Pos[v]);
			const FSeamHead* Prev = Seen.Find(K);
			if (!Prev)
			{
				Seen.Add(K, FSeamHead{ mi, v });
				continue;
			}

			// Pair with the first occurrence only. Three or four meshes can meet at one corner of
			// a coarse chunk; the head keeps every such vertex comparable to the same reference and
			// the extra occurrences are counted rather than averaged in.
			const FSeamMesh& So = Meshes[Prev->Mesh];
			const int32 Kind = (Prev->Mesh == mi)
				? SeamIntraChunk
				: (So.Lod == Sm.Lod ? SeamSameLod : SeamLodInterface);
			const int32 Lod = FMath::Max(So.Lod, Sm.Lod);

			const FVector3f& NA = So.M->Normals[Prev->Vertex];
			const FVector3f& NB = Nrm[v];
			const double Step = AngleBetweenDegrees(FVector(NA), FVector(NB));

			FSeamAngleHistogram& H = VertexStats[Lod * SeamKindCount + Kind];
			H.Add(Step, NA == NB);

			const int32 Lo = FMath::Min(So.Lod, Sm.Lod), Hi = FMath::Max(So.Lod, Sm.Lod);
			++LodPairVerts[Lo][Hi][Kind];

			if (Kind == SeamIntraChunk)
			{
				++PositionsSeenTwice;
				const int32 Plane = ClassifySeamPlane(Pos[v], Sm.OriginL0, Sm.Lod);
				if (Plane == 1)      ++H.Pulled;
				else if (Plane == 0) ++H.Primary;
			}

			if (MaxDetailReports > 0)
			{
				FSeamSample S;
				S.StepDeg = Step;
				S.LodA = So.Lod; S.LodB = Sm.Lod;
				S.KeyA = So.Key; S.KeyB = Sm.Key;
				S.At = FVector::ZeroVector;   // filled below from the position itself
				S.At = (FVector)Pos[v];
				S.NormalA = NA; S.NormalB = NB;
				if (Worst[Kind].Num() < MaxDetailReports)
				{
					Worst[Kind].HeapPush(S);
				}
				else if (Step > Worst[Kind].HeapTop().StepDeg)
				{
					Worst[Kind].HeapPopDiscard();
					Worst[Kind].HeapPush(S);
				}
			}
		}
	}

	for (int32 L = 0; L <= MaxLODToCheck; ++L)
	{
		if (LodChunks[L] == 0) continue;

		for (int32 Kind = 0; Kind < SeamKindCount; ++Kind)
		{
			const FSeamAngleHistogram& H = VertexStats[L * SeamKindCount + Kind];
			if (H.Count == 0) continue;

			UE_LOG(LogVoxelTerrain, Display,
				TEXT("SeamCheck LOD%d verts [%s]: shared=%lld  bitwise-identical=%lld  step <1=%lld 1-5=%lld 5-15=%lld >=15=%lld  mean=%.4f p50=%.2f p90=%.2f p99=%.2f max=%.2f"),
				L, SeamKindName(Kind), H.Count, H.Identical,
				H.Wide[0], H.Wide[1], H.Wide[2], H.Wide[3],
				H.Sum / (double)H.Count, H.Percentile(0.50), H.Percentile(0.90), H.Percentile(0.99), H.Max);

			if (Kind == SeamIntraChunk)
			{
				UE_LOG(LogVoxelTerrain, Display,
					TEXT("SeamCheck LOD%d verts [intra-chunk regular<->slab] planes: pulled=%lld  primary/pinch=%lld"),
					L, H.Pulled, H.Primary);
			}
		}
	}

	}
	// ---------------- edge census ----------------
	//
	// An edge is identified by the bit patterns of its two endpoints in canonical order, so the same
	// edge seen from either side of a seam is the same key. The map value is the first occurrence
	// packed as (mesh << 32 | triangle); the entry is removed as soon as it is paired, which keeps
	// the peak at roughly the edges whose second side has not been reached yet instead of every
	// edge of every resident mesh.
	struct FSeamEdgeFirst { int32 Mesh; int32 Tri; };

	TMap<FEdgePosKey, FSeamEdgeFirst> EdgeFirst;
	EdgeFirst.Reserve((int32)FMath::Min<int64>(TotalTris * 3, MAX_int32));

	TArray<FVector> FaceNormal;           // unit normal per triangle of the mesh being walked
	int64 CrossMeshEdges = 0;

	for (int32 mi = 0; mi < Meshes.Num(); ++mi)
	{
		const FSeamMesh& Sm = Meshes[mi];
		const int32 NumV = Sm.M->Positions.Num();
		const int32 NumI = Sm.M->Indices.Num();
		const int32 NumT = NumI / 3;
		const uint32* Idx = Sm.M->Indices.GetData();
		const FVector3f* Pos = Sm.M->Positions.GetData();
		const FVector3f* Nrm = Sm.M->Normals.GetData();

		FaceNormal.SetNumUninitialized(NumT, EAllowShrinking::No);
		for (int32 t = 0; t < NumT; ++t)
		{
			const int32 I0 = (int32)Idx[t * 3 + 0];
			const int32 I1 = (int32)Idx[t * 3 + 1];
			const int32 I2 = (int32)Idx[t * 3 + 2];
			if (((uint32)I0 | (uint32)I1 | (uint32)I2) >= (uint32)NumV)
			{
				FaceNormal[t] = FVector::ZeroVector;
				continue;
			}
			const FVector P0 = (FVector)Pos[I0], P1 = (FVector)Pos[I1], P2 = (FVector)Pos[I2];
			FVector N = FVector::CrossProduct(P1 - P0, P2 - P0);
			if (N.SizeSquared() > 1e-12) N.Normalize();
			FaceNormal[t] = N;
		}

		for (int32 t = 0; t < NumT; ++t)
		{
			if (FaceNormal[t].SizeSquared() < 1e-12) continue;   // degenerate face carries no dihedral

			const int32 A[3] = { (int32)Idx[t * 3 + 0], (int32)Idx[t * 3 + 1], (int32)Idx[t * 3 + 2] };

			for (int32 e = 0; e < 3; ++e)
			{
				const int32 a = A[e];
				const int32 b = A[(e + 1) % 3];
				FVertexPosKey Ka = FVertexPosKey::From(Pos[a]);
				FVertexPosKey Kb = FVertexPosKey::From(Pos[b]);
				if (Ka == Kb) continue;         // a collapsed edge holds no seam information

				FEdgePosKey Key;
				Key.A = Ka < Kb ? Ka : Kb;
				Key.B = Ka < Kb ? Kb : Ka;

				const FSeamEdgeFirst* First = EdgeFirst.Find(Key);
				if (!First)
				{
					EdgeFirst.Add(Key, FSeamEdgeFirst{ mi, t });
					continue;
				}

				const int32 om = First->Mesh;
				const int32 ot = First->Tri;
				EdgeFirst.Remove(Key);

				// Edges inside one mesh are RunNormalCheck's territory; measuring them twice would
				// only make the totals look bigger.
				if (om == mi) continue;

				const FSeamMesh& So = Meshes[om];
				const int32 ONumV = So.M->Positions.Num();
				const uint32* OIdx = So.M->Indices.GetData();
				const FVector3f* OPos = So.M->Positions.GetData();
				const FVector3f* ONrm = So.M->Normals.GetData();

				const int32 oa0 = (int32)OIdx[ot * 3 + 0];
				const int32 oa1 = (int32)OIdx[ot * 3 + 1];
				const int32 oa2 = (int32)OIdx[ot * 3 + 2];
				if (((uint32)oa0 | (uint32)oa1 | (uint32)oa2) >= (uint32)ONumV) continue;

				// The two faces wind the shared edge in opposite directions, so the endpoints only
				// match after comparing their keys; pairing them wrongly would compare a vertex with
				// its neighbour and report a step that is not there.
				int32 oa = oa0, ob = oa1;
				const FVertexPosKey O0 = FVertexPosKey::From(OPos[oa0]);
				if (!(O0 == Ka))
				{
					// The shared edge is not the (0,1) edge of the other triangle: find it.
					bool bFound = false;
					for (int32 oe = 0; oe < 3 && !bFound; ++oe)
					{
						const int32 c = (int32)OIdx[ot * 3 + oe];
						const int32 d = (int32)OIdx[ot * 3 + (oe + 1) % 3];
						const FVertexPosKey Kc = FVertexPosKey::From(OPos[c]);
						const FVertexPosKey Kd = FVertexPosKey::From(OPos[d]);
						if (Kc == Ka && Kd == Kb) { oa = c; ob = d; bFound = true; }
						else if (Kc == Kb && Kd == Ka) { oa = d; ob = c; bFound = true; }
					}
					if (!bFound) continue;   // not the same edge after all: a hash collision is not possible
				}

				const int32 Kind = (So.Lod == Sm.Lod) ? SeamSameLod : SeamLodInterface;
				const int32 Lod = FMath::Max(So.Lod, Sm.Lod);
				FSeamEdgeStats& ES = EdgeStats[Lod * SeamKindCount + Kind];
				++ES.Edges;
				++CrossMeshEdges;

				const int32 Lo = FMath::Min(So.Lod, Sm.Lod), Hi = FMath::Max(So.Lod, Sm.Lod);
				++LodPairEdges[Lo][Hi][Kind];

				// The other face's normal: recomputed rather than cached, because the cache is only
				// the current mesh's and re-deriving it from the same positions is exact.
				const FVector P0 = (FVector)OPos[oa0], P1 = (FVector)OPos[oa1], P2 = (FVector)OPos[oa2];
				FVector ON = FVector::CrossProduct(P1 - P0, P2 - P0);
				if (ON.SizeSquared() <= 1e-12)
				{
					++ES.SkippedDegenerate;
					continue;
				}
				ON.Normalize();

				const double Dihedral = AngleBetweenDegrees(FaceNormal[t], ON);
				ES.Dihedral.Add(Dihedral, FaceNormal[t] == ON);
				if (Dihedral < 5.0)  ++ES.FlatGeometry;
				if (Dihedral >= 15.0) ++ES.CreasedGeometry;

				const double StepA = AngleBetweenDegrees(FVector(Nrm[a]), FVector(ONrm[oa]));
				const double StepB = AngleBetweenDegrees(FVector(Nrm[b]), FVector(ONrm[ob]));
				const double Step = FMath::Max(StepA, StepB);
				ES.Step.Add(Step, Nrm[a] == ONrm[oa] && Nrm[b] == ONrm[ob]);

				if (Dihedral < 5.0 && Step >= 15.0) ++ES.FlatButStepping;

				if (MaxDetailReports > 0)
				{
					FSeamSample S;
					S.StepDeg = Step;
					S.LodA = So.Lod; S.LodB = Sm.Lod;
					S.KeyA = So.Key; S.KeyB = Sm.Key;
					S.At = (FVector)Pos[a];
					S.NormalA = Nrm[a]; S.NormalB = ONrm[oa];
					if (Worst[Kind].Num() < MaxDetailReports)
					{
						Worst[Kind].HeapPush(S);
					}
					else if (Step > Worst[Kind].HeapTop().StepDeg)
					{
						Worst[Kind].HeapPopDiscard();
						Worst[Kind].HeapPush(S);
					}
				}
			}
		}
	}

	for (int32 L = 0; L <= MaxLODToCheck; ++L)
	{
		if (LodChunks[L] == 0) continue;

		for (int32 Kind = 0; Kind < SeamKindCount; ++Kind)
		{
			const FSeamEdgeStats& ES = EdgeStats[L * SeamKindCount + Kind];
			if (ES.Edges == 0) continue;

			UE_LOG(LogVoxelTerrain, Display,
				TEXT("SeamCheck LOD%d edges [%s]: cross-mesh=%lld  dihedral <1=%lld 1-5=%lld 5-15=%lld >=15=%lld mean=%.2f max=%.2f  |  normal step <1=%lld 1-5=%lld 5-15=%lld >=15=%lld mean=%.4f p99=%.2f max=%.2f"),
				L, SeamKindName(Kind), ES.Edges,
				ES.Dihedral.Wide[0], ES.Dihedral.Wide[1], ES.Dihedral.Wide[2], ES.Dihedral.Wide[3],
				ES.Dihedral.Sum / (double)ES.Dihedral.Count, ES.Dihedral.Max,
				ES.Step.Wide[0], ES.Step.Wide[1], ES.Step.Wide[2], ES.Step.Wide[3],
				ES.Step.Count ? ES.Step.Sum / (double)ES.Step.Count : 0.0,
				ES.Step.Percentile(0.99), ES.Step.Max);

			UE_LOG(LogVoxelTerrain, Display,
				TEXT("SeamCheck LOD%d edges [%s] attribution: flat geometry (<5 deg fold)=%lld  crease (>=15 deg fold)=%lld  flat geometry with normals >=15 deg apart=%lld  degenerate skipped=%lld"),
				L, SeamKindName(Kind), ES.FlatGeometry, ES.CreasedGeometry, ES.FlatButStepping, ES.SkippedDegenerate);
		}
	}

	// Which coarse/fine pair each interface number belongs to.
	for (int32 Lo = 0; Lo <= MaxLODToCheck; ++Lo)
	{
		for (int32 Hi = Lo; Hi <= MaxLODToCheck; ++Hi)
		{
			for (int32 Kind = 0; Kind < SeamKindCount; ++Kind)
			{
				if (LodPairVerts[Lo][Hi][Kind] == 0 && LodPairEdges[Lo][Hi][Kind] == 0) continue;
				UE_LOG(LogVoxelTerrain, Display,
					TEXT("SeamCheck pair LOD%d<->LOD%d [%s]: shared verts=%lld  shared edges=%lld"),
					Lo, Hi, SeamKindName(Kind), LodPairVerts[Lo][Hi][Kind], LodPairEdges[Lo][Hi][Kind]);
			}
		}
	}

	// The acceptance line: the cross-chunk categories are what the eye reads as a seam, and the
	// intra-chunk maximum is what the weld pass has to bring to zero.
	{
		int64 CrossVerts = 0, CrossSteep = 0, IntraVerts = 0, IntraEdges = 0, CrossEdges = 0;
		double CrossSum = 0.0, IntraMax = 0.0;
		FSeamAngleHistogram CrossAll, IntraAll;

		for (int32 L = 0; L <= MaxLODToCheck; ++L)
		{
			for (int32 Kind = 0; Kind < SeamKindCount; ++Kind)
			{
				const FSeamAngleHistogram& H = VertexStats[L * SeamKindCount + Kind];
				if (Kind == SeamIntraChunk)
				{
					IntraVerts += H.Count;
					IntraAll.Identical += H.Identical;
					IntraAll.Wide[0] += H.Wide[0];
					IntraAll.Wide[1] += H.Wide[1];
					IntraAll.Wide[2] += H.Wide[2];
					IntraAll.Wide[3] += H.Wide[3];
					IntraAll.Count += H.Count;
					IntraAll.Sum += H.Sum;
					if (H.Max > IntraMax) IntraMax = H.Max;
				}
				else
				{
					CrossVerts += H.Count;
					CrossSum += H.Sum;
					CrossSteep += H.Wide[3];
					for (int32 B = 0; B < FSeamAngleHistogram::Buckets; ++B)
					{
						CrossAll.Hist[B] += H.Hist[B];
					}
					CrossAll.Count += H.Count;
					CrossAll.Identical += H.Identical;
					CrossAll.Sum += H.Sum;
					if (H.Max > CrossAll.Max) CrossAll.Max = H.Max;
				}

				const FSeamEdgeStats& ES = EdgeStats[L * SeamKindCount + Kind];
				if (Kind == SeamIntraChunk) IntraEdges += ES.Edges;
				else CrossEdges += ES.Edges;
			}
		}

		const double CrossMean = CrossVerts ? CrossSum / (double)CrossVerts : 0.0;
		const double CrossShare = CrossVerts ? 100.0 * (double)CrossSteep / (double)CrossVerts : 0.0;
		const double IntraMean = IntraVerts ? IntraAll.Sum / (double)IntraVerts : 0.0;

		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SeamCheck summary: cross-chunk shared verts=%lld mean=%.4f deg p50=%.2f p90=%.2f p99=%.2f max=%.2f  >=15 deg=%lld (%.2f %%)  bitwise-identical=%lld"),
			CrossVerts, CrossMean, CrossAll.Percentile(0.50), CrossAll.Percentile(0.90),
			CrossAll.Percentile(0.99), CrossAll.Max, CrossSteep, CrossShare, CrossAll.Identical);

		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SeamCheck summary: intra-chunk regular<->slab shared verts=%lld mean=%.4f deg max=%.4f deg  bitwise-identical=%lld  (cross-mesh edges=%lld, intra edges=%lld, positions seen twice=%lld)"),
			IntraVerts, IntraMean, IntraMax, IntraAll.Identical, CrossEdges, IntraEdges, PositionsSeenTwice);

		const bool bCrossOk  = CrossVerts == 0 || (CrossMean < 0.5 && CrossAll.Percentile(0.99) < 2.0 && CrossShare < 0.1);
		const bool bIntraOk  = IntraMax < 0.01;

		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SeamCheck RESULT %s: cross-chunk mean %.4f (want <0.500), p99 %.2f (want <2.00), >=15 deg share %.2f %% (want <0.10), intra-chunk max step %.4f (want <0.01)"),
			(bCrossOk && bIntraOk) ? TEXT("SEAM NORMALS CONTINUOUS") : TEXT("SEAM NORMALS STEP"),
			CrossMean, CrossAll.Percentile(0.99), CrossShare, IntraMax);
	}

	{
		const auto Mem = FPlatformMemory::GetStats();
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("SeamCheck memory: resident meshes=%d  verts=%lld  used %.2f GiB physical, peak %.2f GiB virtual, available %.2f GiB virtual"),
			ChunkMeshes.Num(), TotalVerts,
			(double)Mem.UsedPhysical / (1024.0 * 1024.0 * 1024.0),
			(double)Mem.PeakUsedVirtual / (1024.0 * 1024.0 * 1024.0),
			(double)Mem.AvailableVirtual / (1024.0 * 1024.0 * 1024.0));
	}

	static const TCHAR* const KindPrefix[SeamKindCount] =
	{
		TEXT("  intra-chunk seam at"),
		TEXT("  same-LOD seam at"),
		TEXT("  LOD interface seam at")
	};

	for (int32 Kind = 0; Kind < SeamKindCount; ++Kind)
	{
		for (int32 i = Worst[Kind].Num() - 1; i >= 0; --i)
		{
			const FSeamSample& S = Worst[Kind][i];
			UE_LOG(LogVoxelTerrain, Display,
				TEXT("%s (%.1f, %.1f, %.1f): chunk (%d, %d, %d) LOD%d normal (%.3f, %.3f, %.3f) vs chunk (%d, %d, %d) LOD%d normal (%.3f, %.3f, %.3f), %.2f deg apart"),
				KindPrefix[Kind], S.At.X, S.At.Y, S.At.Z,
				S.KeyA.X, S.KeyA.Y, S.KeyA.Z, S.LodA, S.NormalA.X, S.NormalA.Y, S.NormalA.Z,
				S.KeyB.X, S.KeyB.Y, S.KeyB.Z, S.LodB, S.NormalB.X, S.NormalB.Y, S.NormalB.Z,
				S.StepDeg);
		}
	}
}

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainSeamCheckCmd(
    TEXT("VoxelTerrain.SeamCheck"),
    TEXT("VoxelTerrain.SeamCheck [maxLod] [detail] : measure the normal step ACROSS chunk boundaries (NormalCheck only sees inside one mesh)."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            const int32 MaxLod = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, VoxelLOD::MaxLOD)
                : VoxelLOD::MaxLOD;
            const int32 Detail = Args.Num() > 1 ? FMath::Clamp(FCString::Atoi(*Args[1]), 0, 64) : 8;
            Comp->RunSeamCheck(MaxLod, Detail);
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.SeamCheck: no UVoxelTerrainComponent instance in this world."));
        }
    }));

// Console entry: VoxelTerrain.CoarseCoverFirst [0|1] - fill the world coarse first, or fine first.
// Both leave nothing drawn with a hole in it; they differ in what is drawn while the load runs, and in how
// much meshing is thrown away to get there.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainCoarseCoverFirstCmd(
    TEXT("VoxelTerrain.CoarseCoverFirst"),
    TEXT("VoxelTerrain.CoarseCoverFirst [0|1] : 1 lets a coarse chunk generate and mesh at once, band-less where its finer neighbours do not exist yet, and re-mesh in place when they land (the far region is covered from the first seconds of a load, at the cost of meshing that is thrown away). 0 keeps the current schedule where a coarse chunk waits for the finer neighbour its band would be built against (cheaper in CPU, but the far ring appears only after the near rings are done). Clears the coverage-gap counters so the two settings can be compared in one session."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        const bool bNewValue = Args.Num() > 0 ? (FCString::Atoi(*Args[0]) != 0) : true;

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            if (Comp->bCoarseCoverFirst != bNewValue)
            {
                Comp->bCoarseCoverFirst = bNewValue;
                Comp->ChunkGeometryAbsentSince.Reset();
                Comp->ChunkGeometryTornDown.Reset();
            }
            ++RunCount;
        }

        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageChunks, -VoxelChunkTiming::Counters.CoverageChunks);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageNs, -VoxelChunkTiming::Counters.CoverageNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageMaxNs, -VoxelChunkTiming::Counters.CoverageMaxNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapChunks, -VoxelChunkTiming::Counters.RemeshGapChunks);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapNs, -VoxelChunkTiming::Counters.RemeshGapNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapMaxNs, -VoxelChunkTiming::Counters.RemeshGapMaxNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshInPlaceChunks, -VoxelChunkTiming::Counters.RemeshInPlaceChunks);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshLatticeChanged, -VoxelChunkTiming::Counters.RemeshLatticeChanged);

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("CoarseCoverFirst: %d voxel terrain(s) now %s (a coarse chunk waits for a finer neighbour: %s; coverage-gap counters cleared)"),
            RunCount,
            bNewValue ? TEXT("coarse first") : TEXT("fine first"),
            bNewValue ? TEXT("no") : TEXT("yes"));
    }));

// Console entry: VoxelTerrain.RemeshInPlace [0|1] - the A/B switch of the two re-mesh paths, and the
// coverage-gap census reset that makes the two halves of one session comparable.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainRemeshInPlaceCmd(
    TEXT("VoxelTerrain.RemeshInPlace"),
    TEXT("VoxelTerrain.RemeshInPlace [0|1] : keep a chunk's current mesh on screen while its replacement is generated (1, the default), or drop the chunk first (0, the old behaviour that leaves a hole for the duration of the worker task). Clears the coverage-gap counters so the two settings can be compared in one session."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        const bool bNewValue = Args.Num() > 0 ? (FCString::Atoi(*Args[0]) != 0) : true;

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            if (Comp->bReplaceChunkMeshInPlace != bNewValue)
            {
                Comp->bReplaceChunkMeshInPlace = bNewValue;
                // A chunk torn down under the old setting is still missing its replacement; drop the census
                // entries so a later report does not charge the previous mode's gap to this one.
                Comp->ChunkGeometryAbsentSince.Reset();
                Comp->ChunkGeometryTornDown.Reset();
            }
            ++RunCount;
        }

        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageChunks, -VoxelChunkTiming::Counters.CoverageChunks);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageNs, -VoxelChunkTiming::Counters.CoverageNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.CoverageMaxNs, -VoxelChunkTiming::Counters.CoverageMaxNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapChunks, -VoxelChunkTiming::Counters.RemeshGapChunks);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapNs, -VoxelChunkTiming::Counters.RemeshGapNs);
        FPlatformAtomics::InterlockedAdd(&VoxelChunkTiming::Counters.RemeshGapMaxNs, -VoxelChunkTiming::Counters.RemeshGapMaxNs);

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("RemeshInPlace: %d voxel terrain(s) now %s (re-mesh keeps the old mesh on screen: %s; coverage-gap counters cleared)"),
            RunCount,
            bNewValue ? TEXT("in place") : TEXT("teardown first"),
            bNewValue ? TEXT("yes") : TEXT("no"));
    }));

void UVoxelTerrainComponent::QueueSeamCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports)
{
    bPendingSeamCheck = true;
    PendingSeamCheckLod = FMath::Clamp(MaxLodToCheck, 0, VoxelLOD::MaxLOD);
    PendingSeamCheckDetail = FMath::Clamp(DetailReports, 0, 64);

    if (!bAutoSelfTest || AutoSelfTestRunsLeft <= 0)
    {
        UE_LOG(LogVoxelTerrain, Warning,
            TEXT("SeamCheck: queued but no SelfTest run is scheduled; run VoxelTerrain.AutoSelfTest first."));
    }

    UE_LOG(LogVoxelTerrain, Display, TEXT("SeamCheck: queued for LOD <= %d"), PendingSeamCheckLod);
}

// Schedule a whole-set re-mesh. Only exists to make the mesh stage measurable: VoxelTerrain.RebuildChunks
// itself has to be typed by hand, and a scripted A/B needs it to land after the view has settled.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoRebuildChunksCmd(
	TEXT("VoxelTerrain.AutoRebuildChunks"),
	TEXT("VoxelTerrain.AutoRebuildChunks [delaySec] [normalSource] [weldMethod] : drop and re-request every resident chunk mesh on every voxel terrain in this world once the delay has passed, optionally switching VoxelTerrain.NormalSource and VoxelTerrain.NormalWeld first (-1 leaves a setting alone). Several of these on one command line measure one mesher setting after another in the same process, on the same resident chunk set."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		const float Delay = Args.Num() > 0 ? FCString::Atof(*Args[0]) : 60.f;
		const int32 Source = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : -1;
		const int32 Weld = Args.Num() > 2 ? FCString::Atoi(*Args[2]) : -1;

		int32 Scheduled = 0;
		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			Comp->ScheduleResidentRebuild(FPlatformTime::Seconds() + Delay, Source, Weld);
			++Scheduled;
		}

		if (Scheduled == 0)
		{
			UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoRebuildChunks: no UVoxelTerrainComponent in the world."));
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoSeamCheckCmd(
	TEXT("VoxelTerrain.AutoSeamCheck"),
	TEXT("VoxelTerrain.AutoSeamCheck [maxLod] [detail] : run the cross-chunk seam normal pass after the scheduled SelfTest."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			const int32 MaxLod = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, VoxelLOD::MaxLOD)
				: VoxelLOD::MaxLOD;
			const int32 Detail = Args.Num() > 1 ? FMath::Clamp(FCString::Atoi(*Args[1]), 0, 64) : 8;
			Comp->QueueSeamCheckAfterSelfTest(MaxLod, Detail);
			return;
		}

		UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoSeamCheck: no UVoxelTerrainComponent in the world."));
	}));
// Console entry: VoxelTerrain.RebuildChunks - drop and re-request every resident chunk mesh.
// The normal source itself is the console variable VoxelTerrain.NormalSource (0 / 1 / 2), so it
// is set the usual way: `VoxelTerrain.NormalSource 1`, or -VoxelTerrain.NormalSource=1 on the
// command line. It cannot be a console command as well - the console manager aborts when a name
// is registered twice as two different object types.
static FAutoConsoleCommandWithWorld GVoxelTerrainRebuildChunksCmd(
    TEXT("VoxelTerrain.RebuildChunks"),
    TEXT("VoxelTerrain.RebuildChunks : drop and re-request every resident chunk mesh of every voxel terrain in this world."),
    FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
    {
        if (!World) return;

        UE_LOG(LogVoxelTerrain, Display, TEXT("VoxelTerrain.RebuildChunks: normal source = %d (0 face, 1 flat face, 2 density gradient, 3 welded face), weld method = %d (0 hash, 1 sort)"),
            (int32)FTransvoxelMesher::GetNormalSource(), (int32)FTransvoxelMesher::GetNormalWeldMethod());

        int32 RunCount = 0;
        int32 Rebuilt = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Rebuilt += Comp->RebuildResidentChunks();
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.RebuildChunks: no UVoxelTerrainComponent instance in this world."));
        }
        else
        {
            UE_LOG(LogVoxelTerrain, Display, TEXT("VoxelTerrain.RebuildChunks: re-requested %d chunk meshes (%d component(s))."), Rebuilt, RunCount);
        }
    }));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainStreamRadiusCmd(
    TEXT("VoxelTerrain.StreamRadius"),
    TEXT("VoxelTerrain.StreamRadius <xyChunks> [zChunks] [shell] [maxLod] : change the load radii of every voxel terrain in this world, and optionally how many LOD levels it streams. Use odd values to test that the LOD windows stay coverage-aligned; maxLod 3 measures what the fourth level costs."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        const int32 XY   = (Args.Num() > 0) ? FCString::Atoi(*Args[0]) : 8;
        const int32 Z    = (Args.Num() > 1) ? FCString::Atoi(*Args[1]) : 2;
        const int32 Shell = (Args.Num() > 2) ? FCString::Atoi(*Args[2]) : 2;
        const int32 MaxLod = (Args.Num() > 3) ? FMath::Clamp(FCString::Atoi(*Args[3]), 0, VoxelLOD::MaxLOD) : -1;

        int32 RunCount = 0;
        int32 AppliedMaxLod = MaxLod;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->LOD0RadiusChunksXY = FMath::Max(1, XY);
            Comp->LOD0RadiusChunksZ  = FMath::Max(1, Z);
            Comp->LODShellChunks     = FMath::Max(1, Shell);
            if (MaxLod >= 0)       Comp->StreamingMaxLOD = MaxLod;
            else if (RunCount == 0) AppliedMaxLod = Comp->StreamingMaxLOD;
            ++RunCount;
        }

        UE_LOG(LogVoxelTerrain, Display,
            TEXT("VoxelTerrain.StreamRadius: LOD0 radius %d x %d chunks, shell %d, streaming max LOD %d (%d component(s))."),
            FMath::Max(1, XY), FMath::Max(1, Z), FMath::Max(1, Shell), AppliedMaxLod, RunCount);
    }));

// Console entry: VoxelTerrain.AutoStreamRadius <xyChunks> [zChunks] [shell] [delaySec]
// The A/B form of VoxelTerrain.StreamRadius: it switches the window that many seconds into the same session.
// Two separate -game runs are not a comparison here, because an unfocused window is throttled and a second
// process is not the same machine state; inside one session the only thing that changed between the two
// halves is the window.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoStreamRadiusCmd(
    TEXT("VoxelTerrain.AutoStreamRadius"),
    TEXT("VoxelTerrain.AutoStreamRadius <xyChunks> [zChunks] [shell] [delaySec] [maxLod] : switch every UVoxelTerrainComponent to that streaming window this many seconds from now (maxLod -1 or omitted keeps the current one)."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World || Args.Num() < 1)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoStreamRadius <xyChunks> [zChunks] [shell] [delaySec]"));
            return;
        }

        const int32 XY = FCString::Atoi(*Args[0]);
        const int32 Z = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : 1;
        const int32 Shell = Args.Num() > 2 ? FCString::Atoi(*Args[2]) : 2;
        const double Delay = Args.Num() > 3 ? FCString::Atod(*Args[3]) : 30.0;
        const int32 MaxLod = Args.Num() > 4 ? FMath::Clamp(FCString::Atoi(*Args[4]), 0, VoxelLOD::MaxLOD) : -1;

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->ScheduleStreamRadius(FPlatformTime::Seconds() + Delay, XY, Z, Shell, MaxLod);
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoStreamRadius: no UVoxelTerrainComponent in the world."));
        }
    }));

// Console entry: VoxelTerrain.AlignPolicy [0|1] [delaySec]
// Which coverage-alignment rule the LOD windows are rounded with (VoxelLOD::CoverageAlignment): mode 0 rounds
// every level below the outermost to two chunks, mode 1 to the older 2^(MaxLOD-LOD). Both keep a window bound
// from falling inside a coarser chunk; mode 1 only buys that property by rounding the fine windows far more,
// which is paid for in resident chunks. With no argument it reports the current mode and what both rules would
// ask for at the current radii, shell, MaxLOD and camera, so the size difference is visible before anything is
// measured. With a delay it is the A/B form: one session, one camera path, and only the alignment rule changes.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAlignPolicyCmd(
    TEXT("VoxelTerrain.AlignPolicy"),
    TEXT("VoxelTerrain.AlignPolicy [0|1] [delaySec] : 0 = coverage alignment of two chunks per LOD level (default), 1 = the older 2^(MaxLOD-LOD) rounding; no argument reports the current mode and the windows both rules would build, a delay switches it that many seconds into the session so the two can be measured in one run."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        const bool bReportOnly = (Args.Num() < 1);
        const int32 Mode = bReportOnly ? -1 : ((FCString::Atoi(*Args[0]) != 0) ? 1 : 0);
        const double Delay = Args.Num() > 1 ? FCString::Atod(*Args[1]) : 0.0;

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            if (Mode >= 0)
            {
                if (Delay > 0.0)
                {
                    Comp->ScheduleCoverageAlign(FPlatformTime::Seconds() + Delay, Mode);
                }
                else
                {
                    const int32 OldMode = Comp->CoverageAlignMode;
                    Comp->CoverageAlignMode = Mode;
                    UE_LOG(LogVoxelTerrain, Display,
                        TEXT("VoxelTerrain.AlignPolicy: coverage alignment mode %d (was %d); the next streaming tick rebuilds the LOD windows with it."),
                        Mode, OldMode);
                }
            }

            Comp->LogCoverageAlignment();
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AlignPolicy: no UVoxelTerrainComponent in the world."));
        }
    }));

// Console entry: VoxelTerrain.NestingMargin [n]
// The watertight margin between neighbouring LOD windows (VoxelLOD::EnsureNestingMargin). 1 is the shipped
// value; 0 turns it off, which is how the cost of the margin - and the cracks it prevents - are measured.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainNestingMarginCmd(
    TEXT("VoxelTerrain.NestingMargin"),
    TEXT("VoxelTerrain.NestingMargin [n] : chunks a LOD window must keep between itself and the level below (default 1, 0 = align only, no margin guarantee); no argument reports the current value."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        const bool bReportOnly = (Args.Num() < 1);
        const int32 Margin = bReportOnly ? -1 : FMath::Clamp(FCString::Atoi(*Args[0]), 0, 4);

        int32 RunCount = 0;
        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            if (Margin >= 0)
            {
                const int32 Old = Comp->MinNestingMarginChunks;
                Comp->MinNestingMarginChunks = Margin;
                UE_LOG(LogVoxelTerrain, Display,
                    TEXT("VoxelTerrain.NestingMargin: window margin %d chunk(s) (was %d); the next streaming tick rebuilds the LOD windows with it."),
                    Margin, Old);
            }

            Comp->LogCoverageAlignment();
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.NestingMargin: no UVoxelTerrainComponent in the world."));
        }
    }));

// Console entry: VoxelTerrain.ProbeAt [x y z]
// Answers "is the terrain missing, or is the camera buried?". A chunk mesh is only the solid/air boundary,
// so a camera inside solid rock renders millions of triangles that all face away from it and the screen reads
// as empty. With no arguments the probe runs at the pawn, which is also what AutoMoveView prints after every
// teleport.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainProbeAtCmd(
    TEXT("VoxelTerrain.ProbeAt"),
    TEXT("VoxelTerrain.ProbeAt [x y z] : report whether that world position (default: the pawn) is inside solid voxels, and where the column's terrain surface is."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        FVector At = FVector::ZeroVector;
        if (Args.Num() >= 3)
        {
            At = FVector(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]), FCString::Atod(*Args[2]));
        }
        else
        {
            APlayerController* PC = World->GetFirstPlayerController();
            APawn* Pawn = PC ? PC->GetPawnOrSpectator() : nullptr;
            if (!Pawn)
            {
                UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.ProbeAt <x y z>, or give the pawn a position."));
                return;
            }
            At = Pawn->GetActorLocation();
        }

        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->ProbeVoxelAt(At);
            return;
        }

        UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.ProbeAt: no UVoxelTerrainComponent in the world."));
    }));

// Console entry: VoxelTerrain.MemoryStats
// The numbers to read before touching any streaming radius: what the terrain holds, what the system can
// still hand out, and at which cut level the guard is currently streaming.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainMemoryStatsCmd(
    TEXT("VoxelTerrain.MemoryStats"),
    TEXT("VoxelTerrain.MemoryStats : log the resident voxel cache / mesh footprint, the process and system memory headroom, and the streaming guard state."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->ReportStreamingMemory();
            return;
        }

        UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.MemoryStats: no UVoxelTerrainComponent in the world."));
    }));

// Console entry: VoxelTerrain.MemoryGuard [0|1]
// Off is how a fixed resident set is reproduced (the watertight baselines in Testing_and_QA are recorded
// that way). Leaving it off on a machine that cannot hold the configured windows is how the OOM comes back.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainMemoryGuardCmd(
    TEXT("VoxelTerrain.MemoryGuard"),
    TEXT("VoxelTerrain.MemoryGuard [0|1] : switch the streaming memory guard off (fixed resident set) or on (stream to what the system can hold)."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        const bool bEnable = Args.Num() > 0 ? (FCString::Atoi(*Args[0]) != 0) : true;
        int32 RunCount = 0;

        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->SetStreamingMemoryGuard(bEnable);
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.MemoryGuard: no UVoxelTerrainComponent in the world."));
        }
    }));

// Console entry: VoxelTerrain.MemoryReserve <MB>
// The reserve is the only number in the guard that is a judgement about the machine rather than a
// measurement of it, so it has to be reachable without the editor: a machine with a generous page file can
// spend the terrain more of its commit, and one that is already crowded needs the guard to engage earlier.
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainMemoryReserveCmd(
    TEXT("VoxelTerrain.MemoryReserve"),
    TEXT("VoxelTerrain.MemoryReserve <MB> : how much commit the streaming memory guard refuses to spend (default 768). 0-ish values let the terrain fill the machine; raise it if the guard engages too late."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        if (Args.Num() < 1)
        {
            for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
            {
                UVoxelTerrainComponent* Comp = *It;
                if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;
                UE_LOG(LogVoxelTerrain, Display, TEXT("VoxelTerrain.MemoryReserve: reserve is %d MB."),
                    Comp->MemoryGuardReserveMB);
                return;
            }
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.MemoryReserve: no UVoxelTerrainComponent in the world."));
            return;
        }

        const int32 MB = FMath::Clamp(FCString::Atoi(*Args[0]), 128, 16384);
        int32 RunCount = 0;

        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->MemoryGuardReserveMB = MB;
            Comp->SetStreamingMemoryGuard(Comp->bStreamingMemoryGuard); // clears any cut the old reserve caused
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.MemoryReserve: no UVoxelTerrainComponent in the world."));
        }
        else
        {
            UE_LOG(LogVoxelTerrain, Display,
                TEXT("VoxelTerrain.MemoryReserve: reserve set to %d MB on %d component(s); the guard re-evaluates on the next StreamTick."),
                MB, RunCount);
        }
    }));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainSelfTestCmd(
    TEXT("VoxelTerrain.SelfTest"),
    TEXT("VoxelTerrain.SelfTest [maxLod] [detail] [quantum] : run the manifold / watertight check over the resident chunk meshes. quantum 64 shipped tolerance, 1024 strict probe, -1 strictest the checked region allows."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        int32 RunCount = 0;

        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            // Skip default objects / templates and components that do not belong to this world.
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            const int32 MaxLod = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, VoxelLOD::MaxLOD)
                : VoxelLOD::MaxLOD;
            const int32 Detail = Args.Num() > 1 ? FMath::Clamp(FCString::Atoi(*Args[1]), 0, 64) : 0;
            if (Args.Num() > 2) Comp->SelfTestQuantumPerVoxel = FMath::Clamp(FCString::Atoi(*Args[2]), -1, 1048576);
            Comp->RunWatertightCheck(MaxLod, Detail);
            ++RunCount;
        }

        if (RunCount == 0)
        {
            UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.SelfTest: no UVoxelTerrainComponent instance in this world."));
        }

    }));

// Console entry: VoxelTerrain.AutoSelfTest [delaySeconds] [runs]
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainOverlapCheckCmd(
    TEXT("VoxelTerrain.OverlapCheck"),
    TEXT("VoxelTerrain.OverlapCheck : report resident chunks whose volume is duplicated by finer resident chunks."),
    FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
    {
        if (!World) return;

        for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
        {
            UVoxelTerrainComponent* Comp = *It;
            if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

            Comp->RunVolumeOverlapCheck();
            return;
        }

        UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.OverlapCheck: no UVoxelTerrainComponent in the world."));
    }));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoSelfTestCmd(
	TEXT("VoxelTerrain.AutoSelfTest"),
	TEXT("VoxelTerrain.AutoSelfTest <delaySec> [runs] [maxLod] [detail] [quantum] : schedules the watertight self-test on the first VoxelTerrain component found, so it can be driven from a command line. quantum 64 is the shipped tolerance, 1024 the strict probe, -1 the strictest the checked region allows (as fine as the 32-bit edge keys go, logged against the float32 spacing)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		const float Delay = Args.Num() > 0 ? FCString::Atof(*Args[0]) : 15.f;

		const int32 Runs = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : 3;
		const int32 MaxLod = Args.Num() > 2 ? FCString::Atoi(*Args[2]) : VoxelLOD::MaxLOD;
		const int32 Detail = Args.Num() > 3 ? FMath::Clamp(FCString::Atoi(*Args[3]), 0, 64) : 0;
		const int32 Quantum = Args.Num() > 4 ? FMath::Clamp(FCString::Atoi(*Args[4]), -1, 1048576) : 0;

		int32 Scheduled = 0;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			if (Quantum != 0) Comp->SelfTestQuantumPerVoxel = Quantum;
			Comp->ScheduleSelfTest(Delay, Runs, MaxLod, Detail);
			++Scheduled;
		}

		if (Scheduled == 0)
		{
			UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoSelfTest: no UVoxelTerrainComponent in the world."));
		}
	}));

// ============================================================================
// Debug patch dumps (VoxelTerrain.DumpPatch / VoxelTerrain.DumpCells)
//
// RunWatertightCheck can name a crack but not say why. These dumps print the mesher's own
// input for a small window of one chunk: weights, case index, table class, the table edge
// list and the world position of every crossing. A named crack can then be rebuilt line by
// line in Tools/tv_lod3.py. The data path here mirrors the mesher's, it is not a re-derivation.
// ============================================================================
namespace
{
	// Mirrors of the constants in TransvoxelMesher.cpp / TransvoxelTransition.cpp.
	const int32 DumpGridBit[9] = { 0, 1, 2, 7, 8, 3, 6, 5, 4 };
	const int32 DumpCoarseSource[4] = { 0, 2, 6, 8 };

	const FIntVector DumpCornerOffsets[8] = {
		{ 0,0,0 }, { 1,0,0 }, { 0,1,0 }, { 1,1,0 },
		{ 0,0,1 }, { 1,0,1 }, { 0,1,1 }, { 1,1,1 }
	};

	const TCHAR* DumpFaceName(int32 Face)
	{
		static const TCHAR* const Names[VoxelLOD::FaceCount] =
			{ TEXT("-X"), TEXT("+X"), TEXT("-Y"), TEXT("+Y"), TEXT("-Z"), TEXT("+Z") };
		return (Face >= 0 && Face < VoxelLOD::FaceCount) ? Names[Face] : TEXT("?");
	}

	int32 DumpInt(const TArray<FString>& Args, int32 Index, int32 Default)
	{
		return Args.IsValidIndex(Index) ? FCString::Atoi(*Args[Index]) : Default;
	}
}

// ============================================================
void UVoxelTerrainComponent::DumpTransitionPatch(const FChunkKey& Key, int32 Face,
    int32 Cu0, int32 Cu1, int32 Cv0, int32 Cv1) const
{
	if (Key.LOD <= 0)
	{
		UE_LOG(LogVoxelTerrain, Error, TEXT("DumpPatch: LOD must be > 0."));
		return;
	}

	int32 Axis, Sign;
	VoxelLOD::AxisAndSign(Face, Axis, Sign);
	int32 UAxis, VAxis;
	VoxelLOD::TangentAxes(Face, UAxis, VAxis);

	const int32 N = VoxelConfig::ChunkSize;
	const int32 S = VoxelLOD::Step(Key.LOD);
	const int32 FS = S >> 1;
	const int32 FaceLat = (Sign > 0) ? N : 0;
	const double PlaneL0 = (Sign > 0) ? (double)(N * S) : 0.0;
	const double ChunkSizeWorld = VoxelLOD::ChunkWorldSize(Key.LOD);
	const double Origin[3] = { Key.X * ChunkSizeWorld, Key.Y * ChunkSizeWorld, Key.Z * ChunkSizeWorld };

	const uint8* StoredMask = ChunkTransitionMasks.Find(Key);
	const uint8 Mask = StoredMask ? *StoredMask : 0;

	UE_LOG(LogVoxelTerrain, Display,
		TEXT("DumpPatch chunk (%d, %d, %d) LOD%d face %d(%s) mask=%d axis=%d sign=%d U=%d V=%d FaceLat=%d Step=%d"),
		Key.X, Key.Y, Key.Z, Key.LOD, Face, DumpFaceName(Face), Mask, Axis, Sign, UAxis, VAxis, FaceLat, S);

	FChunkKey FineKeys[4];
	VoxelLOD::FineFaceChunks(Key, Face, FineKeys);
	const FVoxelChunkData* Fine[4] = { nullptr, nullptr, nullptr, nullptr };

	for (int32 i = 0; i < 4; ++i)
	{
		if (const TSharedPtr<FVoxelChunkData>* P = ChunkVoxelData.Find(FineKeys[i]))
		{
			Fine[i] = P->Get();
		}
		UE_LOG(LogVoxelTerrain, Display,
			TEXT("  fine[%d] = chunk (%d, %d, %d) LOD%d : %s"),
			i, FineKeys[i].X, FineKeys[i].Y, FineKeys[i].Z, FineKeys[i].LOD,
			Fine[i] ? TEXT("resident") : TEXT("MISSING"));
	}

	VoxelLOD::FTransitionFaceData Faces;
	if (!VoxelLOD::BuildFineFace(Key, Face, Fine, Faces.Face[Face]))
	{
		UE_LOG(LogVoxelTerrain, Error, TEXT("DumpPatch: BuildFineFace failed (the mesher skips this face)."));
		return;
	}
	const VoxelLOD::FTransitionFineFace& Grid = Faces.Face[Face];

	for (int32 cu = Cu0; cu <= Cu1; ++cu)
	{
		for (int32 cv = Cv0; cv <= Cv1; ++cv)
		{
			int32 W[13];
			for (int32 k = 0; k < 9; ++k)
			{
				W[k] = Grid.Get(2 * cu + (k % 3), 2 * cv + (k / 3));
			}
			for (int32 m = 0; m < 4; ++m)
			{
				W[9 + m] = W[DumpCoarseSource[m]];
			}

			int32 Case = 0;
			for (int32 k = 0; k < 9; ++k)
			{
				if (W[k] < 0) Case |= (1 << DumpGridBit[k]);
			}

			FString Weights;
			for (int32 k = 0; k < 13; ++k)
			{
				Weights += FString::Printf(TEXT("%d "), W[k]);
			}

			if (Case == 0 || Case == 511)
			{
				UE_LOG(LogVoxelTerrain, Display, TEXT("cell cu=%d cv=%d case=%d uniform, no triangles W=[%s]"),
					cu, cv, Case, *Weights);
				continue;
			}

			const int32 Raw = transitionCellClass[Case];
			const int32 Class = Raw & 7;
			const int32 VCount = transitionCellData[Class].geometryCounts >> 4;
			const int32 TCount = transitionCellData[Class].geometryCounts & 0x0F;

			UE_LOG(LogVoxelTerrain, Display,
				TEXT("cell cu=%d cv=%d case=%d raw=%d class=%d flip=%d verts=%d tris=%d W=[%s]"),
				cu, cv, Case, Raw, Class, (Raw & 8) ? 1 : 0, VCount, TCount, *Weights);

			// The table edge list in table order, exactly as the mesher walks it.
			int32 Slot = 0;
			for (int32 e = 0; e < 12; ++e)
			{
				const unsigned char Entry = transitionVertexData[Case][e];
				if (Entry == 0) break;

				const int32 A = (Entry >> 4) & 0xF;
				const int32 B = Entry & 0xF;
				const bool bAPlane = (A < 9);
				const bool bBPlane = (B < 9);
				FString Info;

				if (bAPlane && bBPlane)
				{
					const int32 Au = 2 * cu + (A % 3), Av = 2 * cv + (A / 3);
					const int32 Bu = 2 * cu + (B % 3), Bv = 2 * cv + (B / 3);
					const double WA = (double)W[A], WB = (double)W[B];
					const double T = (WB != WA) ? ((-WA) / (WB - WA)) : 0.5;   // same formula as the mesher

					double Pos[3];
					Pos[Axis] = PlaneL0;
					Pos[UAxis] = (double)Au * FS + (double)(Bu - Au) * FS * T;
					Pos[VAxis] = (double)Av * FS + (double)(Bv - Av) * FS * T;

					Info = FString::Printf(
						TEXT("P%d(%d,%d)-P%d(%d,%d) wA=%d wB=%d t=%.6f pos=(%.4f, %.4f, %.4f)"),
						A, Au, Av, B, Bu, Bv, W[A], W[B], T,
						Pos[0] * VoxelConfig::VoxelSize + Origin[0],
						Pos[1] * VoxelConfig::VoxelSize + Origin[1],
						Pos[2] * VoxelConfig::VoxelSize + Origin[2]);
				}
				else
				{
					const int32 Half = bAPlane ? B : A;
					const int32 Other = bAPlane ? A : B;
					const int32 Lu = cu + ((Half == 10 || Half == 12) ? 1 : 0);
					const int32 Lv = cv + ((Half == 11 || Half == 12) ? 1 : 0);
					const int32 Ou = 2 * cu + (Other % 3), Ov = 2 * cv + (Other / 3);

					int32 Raw3[3], Pulled[3];
					Raw3[Axis] = FaceLat;
					Raw3[UAxis] = Lu;
					Raw3[VAxis] = Lv;
					for (int32 a = 0; a < 3; ++a) Pulled[a] = Raw3[a];
					VoxelLOD::LatticeLocalL0(Raw3[0], Raw3[1], Raw3[2], Mask, Key.LOD, Pulled);

					Info = FString::Printf(
						TEXT("P%d(%d,%d)-H%d lat=(%d,%d,%d) pulled=(%d,%d,%d) wPlane=%d wHalf=%d"),
						bAPlane ? A : -1, bAPlane ? Ou : -1, bAPlane ? Ov : -1, Half,
						Raw3[0], Raw3[1], Raw3[2], Pulled[0], Pulled[1], Pulled[2], W[Other], W[Half]);
				}

				UE_LOG(LogVoxelTerrain, Display, TEXT("  edge %d: %s"), Slot, *Info);
				++Slot;
			}

			FString Tris;
			for (int32 t = 0; t < TCount; ++t)
			{
				const int32 i0 = t * 3;
				Tris += FString::Printf(TEXT("(%d,%d,%d) "),
					transitionCellData[Class].vertexIndex[i0],
					transitionCellData[Class].vertexIndex[i0 + 1],
					transitionCellData[Class].vertexIndex[i0 + 2]);
			}
			UE_LOG(LogVoxelTerrain, Display, TEXT("  tris: %s"), *Tris);
		}
	}
}

// ============================================================
void UVoxelTerrainComponent::DumpChunkCells(const FChunkKey& Key,
    int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1) const
{
	const TSharedPtr<FVoxelChunkData>* DataPtr = ChunkVoxelData.Find(Key);
	if (!DataPtr)
	{
		UE_LOG(LogVoxelTerrain, Error, TEXT("DumpCells: chunk (%d, %d, %d) LOD%d is not resident."),
			Key.X, Key.Y, Key.Z, Key.LOD);
		return;
	}
	const FVoxelChunkData& Chunk = **DataPtr;

	uint8 Mask = 0;
	if (const uint8* StoredMask = ChunkTransitionMasks.Find(Key)) Mask = *StoredMask;

	VoxelLOD::FTransitionFaceData Faces;
	if (Key.LOD > 0 && Mask != 0)
	{
		for (int32 Face = 0; Face < VoxelLOD::FaceCount; ++Face)
		{
			if (!(Mask & (1u << Face))) continue;

			FChunkKey FineKeys[4];
			VoxelLOD::FineFaceChunks(Key, Face, FineKeys);
			const FVoxelChunkData* Fine[4] = { nullptr, nullptr, nullptr, nullptr };
			for (int32 i = 0; i < 4; ++i)
			{
				if (const TSharedPtr<FVoxelChunkData>* P = ChunkVoxelData.Find(FineKeys[i])) Fine[i] = P->Get();
			}
			if (!VoxelLOD::BuildFineFace(Key, Face, Fine, Faces.Face[Face]))
			{
				Mask &= (uint8)~(1u << Face);
				Faces.Face[Face].Weights.Reset();
			}
		}
	}

	const int32 Off = VoxelConfig::PaddedOffset;
	const double ChunkSizeWorld = VoxelLOD::ChunkWorldSize(Key.LOD);
	const double Origin[3] = { Key.X * ChunkSizeWorld, Key.Y * ChunkSizeWorld, Key.Z * ChunkSizeWorld };

	UE_LOG(LogVoxelTerrain, Display, TEXT("DumpCells chunk (%d, %d, %d) LOD%d mask=%d"),
		Key.X, Key.Y, Key.Z, Key.LOD, Mask);

	for (int32 x = X0; x <= X1; ++x)
	{
		for (int32 y = Y0; y <= Y1; ++y)
		{
			for (int32 z = Z0; z <= Z1; ++z)
			{
				int32 W[8];
				bool bPlane[8];
				for (int32 k = 0; k < 8; ++k)
				{
					const int32 C[3] = { x + DumpCornerOffsets[k].X, y + DumpCornerOffsets[k].Y, z + DumpCornerOffsets[k].Z };
					int8 PlaneWeight = 0;
					bPlane[k] = (Key.LOD > 0 && Mask != 0)
						&& VoxelLOD::PlaneWeight(Faces, C, Mask, Key.LOD, PlaneWeight);
					W[k] = bPlane[k] ? (int32)PlaneWeight
						: (int32)Chunk.At(C[0], C[1], C[2]).Weight;
				}

				int32 Case = 0;
				for (int32 k = 0; k < 8; ++k)
				{
					if (W[k] < 0) Case |= (1 << k);
				}

				FString Weights;
				for (int32 k = 0; k < 8; ++k)
				{
					Weights += FString::Printf(TEXT("%s%d"), bPlane[k] ? TEXT("p") : TEXT(""), W[k]);
					if (k < 7) Weights += TEXT(",");
				}

				if (Case == 0 || Case == 255)
				{
					UE_LOG(LogVoxelTerrain, Display, TEXT("cell (%d, %d, %d) case=%d uniform W=[%s]"), x, y, z, Case, *Weights);
					continue;
				}

				const int32 Raw = regularCellClass[Case];
				const int32 Class = Raw & 7;
				const int32 VCount = regularCellData[Class].geometryCounts >> 4;
				const int32 TCount = regularCellData[Class].geometryCounts & 0x0F;

				UE_LOG(LogVoxelTerrain, Display,
					TEXT("cell (%d, %d, %d) case=%d raw=%d class=%d verts=%d tris=%d W=[%s]"),
					x, y, z, Case, Raw, Class, VCount, TCount, *Weights);

				for (int32 v = 0; v < 12; ++v)
				{
					const unsigned short Entry = regularVertexData[Case][v];
					if (Entry == 0) break;

					const int32 A = (Entry >> 4) & 0x0F;
					const int32 B = Entry & 0x0F;
					if (A >= 8 || B >= 8) continue;

					const FIntVector& OA = DumpCornerOffsets[A];
					const FIntVector& OB = DumpCornerOffsets[B];

					const double WA = (double)W[A], WB = (double)W[B];
					const double T = (WB != WA) ? ((-WA) / (WB - WA)) : 0.5;   // same formula as the mesher

					double Pos[3];
					for (int32 a = 0; a < 3; ++a)
					{
						const int32 La = x + OA.X, Lb = x + OB.X;
						const int32 Sa = (a == 0) ? La : (a == 1) ? y + OA.Y : z + OA.Z;
						const int32 Sb = (a == 0) ? Lb : (a == 1) ? y + OB.Y : z + OB.Z;
						Pos[a] = (double)Sa + (double)(Sb - Sa) * T;
					}

					UE_LOG(LogVoxelTerrain, Display,
						TEXT("  edge %d c0=%d c1=%d wA=%d wB=%d t=%.6f pos=(%.4f, %.4f, %.4f)"),
						v, A, B, W[A], W[B], T,
						Pos[0] * VoxelConfig::VoxelSize + Origin[0],
						Pos[1] * VoxelConfig::VoxelSize + Origin[1],
						Pos[2] * VoxelConfig::VoxelSize + Origin[2]);
				}

				FString Tris;
				for (int32 t = 0; t < TCount; ++t)
				{
					const int32 i0 = t * 3;
					Tris += FString::Printf(TEXT("(%d,%d,%d) "),
						regularCellData[Class].vertexIndex[i0],
						regularCellData[Class].vertexIndex[i0 + 1],
						regularCellData[Class].vertexIndex[i0 + 2]);
				}
				UE_LOG(LogVoxelTerrain, Display, TEXT("  tris: %s"), *Tris);
			}
		}
	}
}

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainDumpPatchCmd(
	TEXT("VoxelTerrain.DumpPatch"),
	TEXT("VoxelTerrain.DumpPatch x y z lod face u0 u1 v0 v1 : print the transition cells of one chunk face."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			// Same component selection as VoxelTerrain.SelfTest: skip the class default object and other worlds.
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			Comp->DumpTransitionPatch(
				FChunkKey(DumpInt(Args, 0, 0), DumpInt(Args, 1, 0), DumpInt(Args, 2, 0), DumpInt(Args, 3, 1)),
				DumpInt(Args, 4, 1), DumpInt(Args, 5, 0), DumpInt(Args, 6, 0),
				DumpInt(Args, 7, 0), DumpInt(Args, 8, 0));
			return;
		}

		UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.DumpPatch: no UVoxelTerrainComponent in the world."));
	}));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainDumpCellsCmd(
	TEXT("VoxelTerrain.DumpCells"),
	TEXT("VoxelTerrain.DumpCells x y z lod x0 x1 y0 y1 z0 z1 : print the regular cells of one chunk."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			// Same component selection as VoxelTerrain.SelfTest: skip the class default object and other worlds.
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			Comp->DumpChunkCells(
				FChunkKey(DumpInt(Args, 0, 0), DumpInt(Args, 1, 0), DumpInt(Args, 2, 0), DumpInt(Args, 3, 0)),
				DumpInt(Args, 4, 0), DumpInt(Args, 5, 0), DumpInt(Args, 6, 0),
				DumpInt(Args, 7, 0), DumpInt(Args, 8, 0), DumpInt(Args, 9, 0));
			return;
		}

		UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.DumpCells: no UVoxelTerrainComponent in the world."));
	}));

// ============================================================
void UVoxelTerrainComponent::QueueDumpAfterSelfTest(const FDumpRequest& Request)
{
    PendingDumps.Add(Request);

    if (!bAutoSelfTest || AutoSelfTestRunsLeft <= 0)
    {
        UE_LOG(LogVoxelTerrain, Warning,
            TEXT("Dump: queued but no SelfTest run is scheduled; run VoxelTerrain.AutoSelfTest first."));
    }

    UE_LOG(LogVoxelTerrain, Display, TEXT("Dump: queued %s for chunk (%d, %d, %d) LOD%d"),
        Request.bCells ? TEXT("cells") : TEXT("transition patch"),
        Request.Key.X, Request.Key.Y, Request.Key.Z, Request.Key.LOD);
}

void UVoxelTerrainComponent::QueueNormalCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports)
{
    bPendingNormalCheck = true;
    PendingNormalCheckLod = FMath::Clamp(MaxLodToCheck, 0, VoxelLOD::MaxLOD);
    PendingNormalCheckDetail = FMath::Clamp(DetailReports, 0, 64);

    if (!bAutoSelfTest || AutoSelfTestRunsLeft <= 0)
    {
        UE_LOG(LogVoxelTerrain, Warning,
            TEXT("NormalCheck: queued but no SelfTest run is scheduled; run VoxelTerrain.AutoSelfTest first."));
    }

    UE_LOG(LogVoxelTerrain, Display, TEXT("NormalCheck: queued for LOD <= %d"), PendingNormalCheckLod);
}

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoNormalCheckCmd(
	TEXT("VoxelTerrain.AutoNormalCheck"),
	TEXT("VoxelTerrain.AutoNormalCheck [maxLod] [detail] : run the shading-quality pass after the scheduled SelfTest."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			const int32 MaxLod = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, VoxelLOD::MaxLOD)
				: VoxelLOD::MaxLOD;
			const int32 Detail = Args.Num() > 1 ? FMath::Clamp(FCString::Atoi(*Args[1]), 0, 64) : 8;
			Comp->QueueNormalCheckAfterSelfTest(MaxLod, Detail);
			return;
		}

		UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoNormalCheck: no UVoxelTerrainComponent in the world."));
	}));

	// ---------------------------------------------------------------------------
	// VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delaySeconds] [repeat] [stepSeconds] [sweep]
	//
	// Queues moves of the view target that StreamTick applies on the game thread. The watertight
	// and overlap verdicts are usually taken on a settled world; the failures that were hard to
	// find all happened while the camera was travelling, when a chunk is kept by the unload slack
	// on one side and dropped by the coverage rule on the other. Repeating the move tests several
	// crossings of a chunk boundary in one run.
	//
	// sweep defaults to 1, which is a real move and therefore a blocked one: a downward move stops
	// at the surface and the run silently measures a camera that never moved. sweep 0 teleports, so
	// a descent through the terrain can actually be measured.
	// ---------------------------------------------------------------------------
	static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoMoveViewCmd(
		TEXT("VoxelTerrain.AutoMoveView"),
		TEXT("VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delaySeconds] [repeat] [stepSeconds] [sweep] [keepInAir] : queue moves of the view target so streaming is measured while the camera travels. keepInAir (default 1) stops the sequence before the view target ends up inside solid rock."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World) return;

			const FVector Offset(
				Args.Num() > 0 ? FCString::Atof(*Args[0]) : 1000.0f,
				Args.Num() > 1 ? FCString::Atof(*Args[1]) : 1000.0f,
				Args.Num() > 2 ? FCString::Atof(*Args[2]) : 0.0f);
			const double Delay = Args.Num() > 3 ? FMath::Max(0.0, FCString::Atod(*Args[3])) : 0.0;
			const int32 Repeat = Args.Num() > 4 ? FMath::Clamp(FCString::Atoi(*Args[4]), 1, 256) : 1;
			const double Step = Args.Num() > 5 ? FMath::Max(0.5, FCString::Atod(*Args[5])) : 3.0;
			const bool bSweep = Args.Num() > 6 ? (FCString::Atoi(*Args[6]) != 0) : true;
			const bool bKeepInAir = Args.Num() > 7 ? (FCString::Atoi(*Args[7]) != 0) : true;

			int32 RunCount = 0;
			const double Now = FPlatformTime::Seconds();

			for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
			{
				if (!IsValid(*It) || (*It)->GetWorld() != World) continue;
				++RunCount;
				for (int32 r = 0; r < Repeat; ++r)
				{
					(*It)->AddPendingViewMove(Now + Delay + (double)r * Step, Offset, bSweep, bKeepInAir);
				}
			}

			if (RunCount > 0)
			{
				UE_LOG(LogVoxelTerrain, Display,
					TEXT("VoxelTerrain.AutoMoveView: queued %d move(s) of (%.0f, %.0f, %.0f) cm every %.1f s, first in %.1f s, for %d component(s)."),
					Repeat, Offset.X, Offset.Y, Offset.Z, Step, Delay, RunCount);
				return;
			}

			UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoMoveView: no UVoxelTerrainComponent in the world."));
		}));

	// ---------------------------------------------------------------------------
	// VoxelTerrain.BenchEdit [radiusWorldUnits] [iterations]
	//
	// Editing only re-meshes the edited cell box, but the shading pass at the end of
	// GenerateRegularPartial is a different question: FaceNormal recomputes every vertex of the
	// whole chunk mesh, because the filter above it has just deleted triangles whose normals the
	// surviving vertices still carry, while FlatFaceNormal only splits the triangles this call
	// appended. BenchEdit carves and fills a brush a few times near the view target and reports the
	// two halves of the rebuild separately, so the price of a normal source on the editing path is
	// a number rather than an argument.
	// ---------------------------------------------------------------------------
	static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainBenchEditCmd(
		TEXT("VoxelTerrain.BenchEdit"),
		TEXT("VoxelTerrain.BenchEdit [radiusWorldUnits] [iterations] [delaySeconds] [spread] : carve and fill a sphere brush near the view target and report where the partial re-mesh time goes. With a delay the measurement runs that many seconds later, once the world has streamed in. spread 1 edits one pair per streaming tick instead of one synchronous burst, which is the rate a held mouse button edits at, and leaves the frame rate to the StreamDiag windows."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World) return;

			const float Radius = Args.Num() > 0 ? FMath::Clamp(FCString::Atof(*Args[0]), 50.0f, 2000.0f) : 300.0f;
			const int32 Iterations = Args.Num() > 1 ? FMath::Clamp(FCString::Atoi(*Args[1]), 1, 64) : 8;
			const float Delay = Args.Num() > 2 ? FMath::Max(0.0f, FCString::Atof(*Args[2])) : 0.0f;
			const int32 Spread = Args.Num() > 3 ? FCString::Atoi(*Args[3]) : 0;

			for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
			{
				if (!IsValid(*It) || (*It)->GetWorld() != World) continue;
				UVoxelTerrainComponent* Comp = *It;

				if (Spread != 0)
				{
					// Same spot the burst benchmark would use: under the view target.
					FVector Centre = FVector::ZeroVector;
					if (APlayerController* PC = World->GetFirstPlayerController())
					{
						if (APawn* Pawn = PC->GetPawnOrSpectator())
						{
							Centre = Pawn->GetActorLocation();
						}
						}
					Centre.Z -= 150.0f;

					Comp->ScheduleBenchEditSpread(FPlatformTime::Seconds() + (double)FMath::Max(1.0f, Delay), Radius, Iterations, Centre);
					return;
				}

				if (Delay > 0.0f)
				{
					Comp->ScheduleBenchEdit(FPlatformTime::Seconds() + (double)Delay, Radius, Iterations);
					return;
				}

				Comp->RunBenchEdit(Radius, Iterations);
				return;
			}

			UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.BenchEdit: no UVoxelTerrainComponent in the world."));
		}));

// ---------------------------------------------------------------------------
// VoxelTerrain.EditStats [reset]
//
// Prints the editing split measured since the last report (or since the level loaded): what one
// ApplyEdit costs in voxels, chunk re-mesh, bounds, the render copy, the physics section and the
// coarse shells it invalidated. With `reset` the counters are cleared instead.
// ---------------------------------------------------------------------------
static FAutoConsoleCommand GVoxelTerrainEditStatsCmd(
	TEXT("VoxelTerrain.EditStats"),
	TEXT("VoxelTerrain.EditStats [reset] : print (or clear) the per-edit cost split."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		VoxelChunkTiming::ReportEdits();
	}));

static FAutoConsoleCommand GVoxelTerrainEditStatsResetCmd(
	TEXT("VoxelTerrain.EditStats.Reset"),
	TEXT("VoxelTerrain.EditStats.Reset : clear the per-edit cost counters."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		VoxelChunkTiming::ResetEditCounters();
	}));

// ---------------------------------------------------------------------------
// VoxelTerrain.CollisionRebuildsPerTick [n]
//
// How many chunks an edit burst is allowed to re-cook collision for per frame. 1-2 is the smoothest
// (the cook is spread over more frames), a number as large as the chunks one edit touches (~9) is the
// old behaviour: everything cooked inside the click frame. Set it while holding a mouse button and
// watch which side of the trade the frame time is on.
// ---------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainCollisionRebuildsCmd(
	TEXT("VoxelTerrain.CollisionRebuildsPerTick"),
	TEXT("VoxelTerrain.CollisionRebuildsPerTick [n] : how many edited chunks are re-cooked for collision per frame (1-64). Without an argument, reports the current value."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		const int32 Value = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 1, 64) : 0;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			if (!IsValid(Comp) || Comp->IsTemplate()) continue;
			if (World && Comp->GetWorld() != World) continue;

			if (Value > 0)
			{
				Comp->CollisionRebuildsPerTick = Value;
			}

			UE_LOG(LogVoxelTerrain, Display,
				TEXT("VoxelTerrain.CollisionRebuildsPerTick: %d chunk(s) per frame, %d chunk(s) waiting for a cook."),
				Comp->CollisionRebuildsPerTick, Comp->GetDirtyCollisionChunkCount());
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoDumpPatchCmd(
	TEXT("VoxelTerrain.AutoDumpPatch"),
	TEXT("VoxelTerrain.AutoDumpPatch x y z lod face u0 u1 v0 v1 : dump those transition cells after the scheduled SelfTest."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			// Same component selection as VoxelTerrain.SelfTest: skip the class default object and other worlds.
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			UVoxelTerrainComponent::FDumpRequest Request;
			Request.Key = FChunkKey(DumpInt(Args, 0, 0), DumpInt(Args, 1, 0), DumpInt(Args, 2, 0), DumpInt(Args, 3, 1));
			Request.bCells = false;
			Request.Face = DumpInt(Args, 4, 1);
			Request.U0 = DumpInt(Args, 5, 0);
			Request.U1 = DumpInt(Args, 6, 0);
			Request.V0 = DumpInt(Args, 7, 0);
			Request.V1 = DumpInt(Args, 8, 0);
			Comp->QueueDumpAfterSelfTest(Request);
			return;
		}

		UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoDumpPatch: no UVoxelTerrainComponent in the world."));
	}));

static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoDumpCellsCmd(
	TEXT("VoxelTerrain.AutoDumpCells"),
	TEXT("VoxelTerrain.AutoDumpCells x y z lod x0 x1 y0 y1 z0 z1 : dump those regular cells after the scheduled SelfTest."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World) return;

		for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
		{
			UVoxelTerrainComponent* Comp = *It;
			// Same component selection as VoxelTerrain.SelfTest: skip the class default object and other worlds.
			if (!IsValid(Comp) || Comp->IsTemplate() || Comp->GetWorld() != World) continue;

			UVoxelTerrainComponent::FDumpRequest Request;
			Request.Key = FChunkKey(DumpInt(Args, 0, 0), DumpInt(Args, 1, 0), DumpInt(Args, 2, 0), DumpInt(Args, 3, 0));
			Request.bCells = true;
			Request.X0 = DumpInt(Args, 4, 0);
			Request.X1 = DumpInt(Args, 5, 0);
			Request.Y0 = DumpInt(Args, 6, 0);
			Request.Y1 = DumpInt(Args, 7, 0);
			Request.Z0 = DumpInt(Args, 8, 0);
			Request.Z1 = DumpInt(Args, 9, 0);
			Comp->QueueDumpAfterSelfTest(Request);
			return;
		}

		UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoDumpCells: no UVoxelTerrainComponent in the world."));
	}));

	// ---------------------------------------------------------------------------
	// VoxelTerrain.AutoQuit [seconds]
	//
	// Ends the session so a scripted run has a finish line. -ExecCmds fires once at startup while the
	// work it schedules (AutoSelfTest, AutoNormalCheck, BenchEdit) reports a minute or more later, and
	// a -game command line run never closes by itself: without this, driving the regression from a
	// script means killing the process and hoping the log got flushed. The delay counts from the
	// command, so it has to cover everything it was queued behind.
	// ---------------------------------------------------------------------------
	static FAutoConsoleCommandWithWorldAndArgs GVoxelTerrainAutoQuitCmd(
		TEXT("VoxelTerrain.AutoQuit"),
		TEXT("VoxelTerrain.AutoQuit [seconds] : end the session that many seconds from now, so a scripted run finishes on its own."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
		{
			if (!World) return;

			const double Delay = Args.Num() > 0 ? FMath::Max(0.0, FCString::Atod(*Args[0])) : 10.0;

			for (TObjectIterator<UVoxelTerrainComponent> It; It; ++It)
			{
				if (!IsValid(*It) || (*It)->GetWorld() != World) continue;
				(*It)->ScheduleQuit(FPlatformTime::Seconds() + Delay);
				return;
			}

			// Nothing to measure either way: end the run instead of letting it tick forever.
			UE_LOG(LogVoxelTerrain, Warning, TEXT("VoxelTerrain.AutoQuit: no UVoxelTerrainComponent in the world, exiting."));
			if (GEngine) GEngine->Exec(World, TEXT("Quit"));
		}));

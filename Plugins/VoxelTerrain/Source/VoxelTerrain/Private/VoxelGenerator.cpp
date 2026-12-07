// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VoxelGenerator.h"
#include "HAL/CriticalSection.h"   // FCriticalSection / FScopeLock
#include <atomic>                  // std::atomic<uint32> publication counter

// ============================================================
// Static member definitions: process-wide shared noise layer caches (see UVoxelGenerator)
// ============================================================
TSharedPtr<TArray<UVoxelGenerator::FNoiseLayerData>> UVoxelGenerator::GlobalNoiseLayers = nullptr;
TSharedPtr<TArray<UVoxelGenerator::FNoiseLayer3DData>> UVoxelGenerator::GlobalNoiseLayers3D = nullptr;

// ============================================================
// Publication of those caches (see VoxelNoiseTables in VoxelGenerator.h)
// ============================================================
namespace VoxelNoiseTables
{
    namespace Private
    {
        // Bumped once per publication, under Lock. A reader compares it against the version its own
        // snapshot was taken at: a relaxed load and a predictable branch per sample, no reference counting
        // in the sampling path (GenerateChunk does 4 096 2D reads and up to two 3D reads per voxel, and the
        // caves are exactly where that would show up in a frame). Only when a new set has been published -
        // once per BeginPlay of a terrain component - does the reader take the lock and re-copy.
        static std::atomic<uint32> Version(0);
        static FCriticalSection Lock;

        struct FSnapshot
        {
            TSharedPtr<TArray<UVoxelGenerator::FNoiseLayerData>> Layers2D;
            TSharedPtr<TArray<UVoxelGenerator::FNoiseLayer3DData>> Layers3D;
            uint32 Version = 0xFFFFFFFFu;   // never equals a published version, so the first read refreshes
        };

        // Per-thread, so a worker's own reference is what keeps the array it is walking alive: the publisher
        // can hand the statics over to a new set and the old arrays survive until every thread that was
        // sampling them has refreshed. Written only by its own thread. Get() must not be re-entered while a
        // caller still holds the reference it returned - the samplers here do not recurse.
        thread_local FSnapshot Local;
    };

    void Publish(
        TSharedPtr<TArray<UVoxelGenerator::FNoiseLayerData>> Layers2D,
        TSharedPtr<TArray<UVoxelGenerator::FNoiseLayer3DData>> Layers3D)
    {
        using namespace Private;
        FScopeLock ScopedLock(&Lock);
        UVoxelGenerator::GlobalNoiseLayers = MoveTemp(Layers2D);
        UVoxelGenerator::GlobalNoiseLayers3D = MoveTemp(Layers3D);
        Version.fetch_add(1, std::memory_order_release);
    }

    FORCEINLINE const Private::FSnapshot& Get()
    {
        using namespace Private;
        if (Local.Version != Version.load(std::memory_order_acquire))
        {
            FScopeLock ScopedLock(&Lock);
            // Re-read inside the lock: the publisher may have published again between the test and here.
            Local.Version = Version.load(std::memory_order_acquire);
            Local.Layers2D = UVoxelGenerator::GlobalNoiseLayers;
            Local.Layers3D = UVoxelGenerator::GlobalNoiseLayers3D;
        }
        return Local;
    }
}

namespace
{
    FORCEINLINE float SmoothMax(float a, float b, float k)
    {
        const float h = FMath::Clamp(0.5f + 0.5f * (b - a) / k, 0.f, 1.f);
        return FMath::Lerp(a, b, h) + k * h * (1.f - h);
    }

#if VOXEL_USE_NOISE_TEXTURE
    // Lattice wrap, two forms, one result.
    //
    // This wrap is the hottest arithmetic in a texture read: the original expression costs a float
    // division (V / S) and the +1 cell costs an integer modulo, and on the cores this plugin is developed
    // on a 32-bit integer divide is ~20-25 cycles - six of them per 3D read, ~150 cycles per read.
    // When the tile size is a power of two (every seamless noise texture this build ships with) dividing
    // by S and multiplying by 1/S are the *same* IEEE-754 operation: both operands are exact powers of
    // two, so the scaling is exact with no rounding, floor() of it is exact, and multiplying the floored
    // value back by S is exact for any tile size that fits an array index. x % S is x & (S-1) for a
    // non-negative x, which is what x0 + 1 always is here (x0 comes from a wrapped value in [0, S)).
    // A non-power-of-two tile size keeps the original expression verbatim, so no configured terrain
    // changes by even one bit - the samples are bitwise identical, which is what the watertight contract
    // between a coarse chunk and its finer neighbours depends on.
    FORCEINLINE float WrapLattice(float V, float S, float InvS, bool bPow2)
    {
        const float f = bPow2
            ? V - FMath::FloorToFloat(V * InvS) * S
            : V - FMath::FloorToFloat(V / S) * S;
        return f < 0.f ? f + S : f;
    }

    FORCEINLINE bool IsPow2Tile(int32 Size) { return (Size & (Size - 1)) == 0; }

    FORCEINLINE int32 NextTileIndex(int32 IndexPlusOne, int32 Size, bool bPow2)
    {
        return bPow2 ? (IndexPlusOne & (Size - 1)) : (IndexPlusOne % Size);
    }

    FORCEINLINE float SampleTex(const TSharedPtr<TArray<float>>& D, int32 Size, const FVector2D& UV)
    {
        if (Size <= 0 || !D.IsValid()) return 0.5f;
        const float S = (float)Size;
        const bool bPow2 = IsPow2Tile(Size);
        const float InvS = 1.f / S;

        float fx = WrapLattice(UV.X, S, InvS, bPow2);
        float fy = WrapLattice(UV.Y, S, InvS, bPow2);

        const int32 x0 = (int32)fx; const int32 y0 = (int32)fy;
        const int32 x1 = NextTileIndex(x0 + 1, Size, bPow2); const int32 y1 = NextTileIndex(y0 + 1, Size, bPow2);
        const float tx = fx - x0; const float ty = fy - y0;

        // Raw data pointer instead of TArray::operator[]: the indexed form carries an index range check
        // outside Shipping, and this is four accesses per read, one per column of every chunk.
        const float* RESTRICT A = D->GetData();
        return FMath::Lerp(
            FMath::Lerp(A[y0 * Size + x0], A[y0 * Size + x1], tx),
            FMath::Lerp(A[y1 * Size + x0], A[y1 * Size + x1], tx),
            ty
        );
    }

    FORCEINLINE float SampleTex3D(const TSharedPtr<TArray<float>>& D, int32 Size, const FVector& UVW)
    {
        if (Size <= 0 || !D.IsValid()) return 0.5f;
        const float S = (float)Size;
        const bool bPow2 = IsPow2Tile(Size);
        const float InvS = 1.f / S;

        const float fx = WrapLattice(UVW.X, S, InvS, bPow2);
        const float fy = WrapLattice(UVW.Y, S, InvS, bPow2);
        const float fz = WrapLattice(UVW.Z, S, InvS, bPow2);

        const int32 x0 = (int32)fx; const int32 y0 = (int32)fy; const int32 z0 = (int32)fz;
        const int32 x1 = NextTileIndex(x0 + 1, Size, bPow2);
        const int32 y1 = NextTileIndex(y0 + 1, Size, bPow2);
        const int32 z1 = NextTileIndex(z0 + 1, Size, bPow2);

        const float tx = fx - x0; const float ty = fy - y0; const float tz = fz - z0;

        // Same eight addresses as before, reached with four row bases instead of eight
        // `z * ZStride + y * Size + x` expressions: sixteen fewer integer multiplies per read, on a
        // function that is called twice for every voxel that a cave can reach.
        const float* RESTRICT A = D->GetData();
        const int32 ZStride = Size * Size;
        const int32 b00 = z0 * ZStride + y0 * Size;
        const int32 b10 = z0 * ZStride + y1 * Size;
        const int32 b01 = z1 * ZStride + y0 * Size;
        const int32 b11 = z1 * ZStride + y1 * Size;

        const float v00 = FMath::Lerp(A[b00 + x0], A[b00 + x1], tx);
        const float v10 = FMath::Lerp(A[b10 + x0], A[b10 + x1], tx);
        const float v01 = FMath::Lerp(A[b01 + x0], A[b01 + x1], tx);
        const float v11 = FMath::Lerp(A[b11 + x0], A[b11 + x1], tx);

        const float v0 = FMath::Lerp(v00, v10, ty);
        const float v1 = FMath::Lerp(v01, v11, ty);
        return FMath::Lerp(v0, v1, tz);
    }
#endif
}

// ============================================================
// Native (procedural) noise
// ============================================================
float UVoxelGenerator::Fbm(const FVector& P) const
{
    float Sum = 0.f;
    float Amp = 1.f;
    float Freq = 1.f;
    float Norm = 0.f;
    const FVector Offset(Settings.Seed * 13.37f, Settings.Seed * 7.77f, Settings.Seed * 3.21f);

    for (int32 i = 0; i < Settings.Octaves; ++i)
    {
        Sum += Amp * FMath::PerlinNoise3D(P * Freq + Offset);
        Norm += Amp;
        Amp *= Settings.Persistence;
        Freq *= Settings.Lacunarity;
    }
    return Norm > 0.f ? Sum / Norm : 0.f;
}

float UVoxelGenerator::Fbm2D(const FVector2D& P) const
{
    float Sum = 0.f;
    float Amp = 1.f;
    float Freq = 1.f;
    float Norm = 0.f;
    const FVector2D Offset(Settings.Seed * 13.37f, Settings.Seed * 7.77f);

    for (int32 i = 0; i < Settings.Octaves; ++i)
    {
        Sum += Amp * FMath::PerlinNoise2D(P * Freq + Offset);
        Norm += Amp;
        Amp *= Settings.Persistence;
        Freq *= Settings.Lacunarity;
    }
    return Norm > 0.f ? Sum / Norm : 0.f;
}

// ============================================================
// Multi-layer texture noise
// ============================================================
float UVoxelGenerator::TexFbm2D(const FVector2D& WorldXY) const
{
#if VOXEL_USE_NOISE_TEXTURE
    // Snapshot, not the static: see VoxelNoiseTables in VoxelGenerator.h. The returned reference is to this
    // thread's own storage and this function does not re-enter Get().
    const TSharedPtr<TArray<FNoiseLayerData>>& Layers = VoxelNoiseTables::Get().Layers2D;
    if (Layers.IsValid() && Layers->Num() > 0)
    {
        float TotalNoise = 0.f;
        float TotalAmplitude = 0.f;

        for (const FNoiseLayerData& Layer : *Layers)
        {
            if (Layer.Size <= 0 || !Layer.Data.IsValid()) continue;

            const float BaseScale = 0.015f;
            const float FinalFreq = Settings.NoiseFreq * BaseScale * Layer.Frequency;
            const FVector2D UV = WorldXY * FinalFreq * Layer.Size + Layer.Offset;
            const float N = SampleTex(Layer.Data, Layer.Size, UV);
            const float Val = (N * 2.f - 1.f) * Layer.Amplitude;

            TotalNoise += Val;
            TotalAmplitude += Layer.Amplitude;
        }
        if (TotalAmplitude > 0.f) return TotalNoise / TotalAmplitude;
    }
#endif
    return Fbm2D(WorldXY * Settings.NoiseFreq);
}

float UVoxelGenerator::TexFbm3D(const FVector& WorldXYZ) const
{
#if VOXEL_USE_NOISE_TEXTURE
    // Snapshot for the same reason as TexFbm2D, and this one is called twice per voxel a cave can reach.
    const TSharedPtr<TArray<FNoiseLayer3DData>>& Layers = VoxelNoiseTables::Get().Layers3D;
    if (Layers.IsValid() && Layers->Num() > 0)
    {
        float TotalNoise = 0.f;
        float TotalAmplitude = 0.f;

        for (const FNoiseLayer3DData& Layer : *Layers)
        {
            if (Layer.Size <= 0 || !Layer.Data.IsValid()) continue;

            const float FinalFreq = 0.015f * Layer.Frequency;
            const FVector UVW = WorldXYZ * (FinalFreq * Layer.Size) + Layer.Offset;

            const float N = SampleTex3D(Layer.Data, Layer.Size, UVW);
            const float Val = (N * 2.f - 1.f) * Layer.Amplitude;

            TotalNoise += Val;
            TotalAmplitude += Layer.Amplitude;
        }
        if (TotalAmplitude > 0.f) return TotalNoise / TotalAmplitude;
    }
#endif
    return Fbm(WorldXYZ);
}


float UVoxelGenerator::SampleDensityWithSurface(const FVector& WorldPos, float SurfaceZ) const
{
    const float SurfaceDensity = SurfaceZ - WorldPos.Z;
    if (SurfaceDensity <= 0.f) return SurfaceDensity;

    // Cave mask: a cheap native Perlin lookup instead of an expensive 3D texture read
    const FVector MaskP = WorldPos * (Settings.NoiseFreq * 0.25f);
    const float MaskNoise = FMath::PerlinNoise3D(MaskP);
    const float MaskThreshold = Settings.CaveThreshold;
    const float MaskBlend = 0.1f;

    const float t = FMath::Clamp((MaskNoise - (MaskThreshold - MaskBlend)) / (2.f * MaskBlend), 0.f, 1.f);
    const float CaveWeight = t * t * (3.f - 2.f * t);

    if (CaveWeight <= 0.f) return SurfaceDensity;

    // Cave shape: two 3D texture lookups
    const FVector CaveP = WorldPos * (Settings.NoiseFreq * 0.7f);
    const float A = TexFbm3D(CaveP);
    const float B = TexFbm3D(CaveP + FVector(317.0f, 173.0f, 97.0f));

    const float BaseRadius = 0.15f;
    const float EffectiveRadius = BaseRadius * CaveWeight;

    const float DistA = FMath::Abs(A) - EffectiveRadius;
    const float DistB = FMath::Abs(B) - EffectiveRadius;
    const float Dist = SmoothMax(DistA, DistB, 0.05f);

    const float CaveFreq = Settings.NoiseFreq * 0.7f;
    const float NoiseToWorldScale = 1.0f / (CaveFreq + 1e-5f);
    const float K_Noise = 1.2f;

    const float CaveDensity = Dist * NoiseToWorldScale * K_Noise;
    return FMath::Min(SurfaceDensity, CaveDensity);
}

// ============================================================
// Voxel data generation (2D noise is cached per column)
// ============================================================
void UVoxelGenerator::GenerateChunk(
    int32 ChunkX, int32 ChunkY, int32 ChunkZ,
    int32 LOD,
    FVoxelChunkData& OutChunk) const
{

    auto *OutVoxels = OutChunk.Voxels.GetData();

    const int32 N = VoxelConfig::PaddedStride;
    const int32 S = 1 << LOD;
    const float Step = VoxelConfig::VoxelSize * S;

    const FVector Origin(
        ChunkX * VoxelConfig::ChunkSize * Step,
        ChunkY * VoxelConfig::ChunkSize * Step,
        ChunkZ * VoxelConfig::ChunkSize * Step);

    constexpr float Scale = 150.f;
    constexpr float InvScale = 1.f / Scale;
    const float InvVoxelSize = 1.f / VoxelConfig::VoxelSize;


    const float StartX = Origin.X - VoxelConfig::PaddedOffset * Step;
    const float StartY = Origin.Y - VoxelConfig::PaddedOffset * Step;
    const float StartZ = Origin.Z - VoxelConfig::PaddedOffset * Step;

    for (int32 ix = 0; ix < N; ++ix)
    {
        const float WX = StartX + ix * Step;

        for (int32 iy = 0; iy < N; ++iy)
        {
            const float WY = StartY + iy * Step;

            // Main optimisation: the (X, Y) 2D noise is evaluated once per column instead of once per voxel
            const float SurfaceNoise = TexFbm2D(FVector2D(WX, WY));
            const float SurfaceZ = Settings.BaseWorldZ + SurfaceNoise * Settings.HillHeight;
            OutChunk.SurfaceAt(ix, iy) = SurfaceZ - VoxelConfig::VoxelSize;

            for (int32 iz = 0; iz < N; ++iz)
            {
                const float WZ = StartZ + iz * Step;
                const FVector WP(WX, WY, WZ);

                const float D = -SampleDensityWithSurface(WP, SurfaceZ);
                const float W = FMath::Clamp(D * InvScale, -1.f, 1.f);
                int8 FinalWeight = (FVoxelWeight)FMath::RoundToInt(W * 127.f);

                // A sample that lands exactly on the isosurface (weight 0) makes the surface run
                // through a grid corner or along a whole grid edge. Four cells then meet on that
                // edge, each emitting triangles: a genuine local non-manifold (the watertight
                // self-test reports 4 uses of one edge). Push such samples to the nearest non-zero
                // weight, which moves the surface by at most half a quantisation step. The Python
                // reference avoids the same degeneracy by scaling weights (Tools/tv_lod3.py).
                if (FinalWeight == 0) FinalWeight = (W >= 0.f) ? 1 : -1;

   

                OutVoxels[(ix * N + iy) * N + iz].Weight = FinalWeight;
            }
        }
    }
}

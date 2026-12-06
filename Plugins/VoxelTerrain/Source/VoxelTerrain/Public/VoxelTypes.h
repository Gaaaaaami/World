// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"

/** Density weight: negative means solid, see FVoxel::IsSolid(). */
using FVoxelWeight = int8;

/**
 * One voxel sample: the density weight, and nothing else.
 *
 * sizeof(FVoxel) is the most expensive number in the plugin. A resident chunk caches
 * PaddedStride^3 = 300 763 samples, so every byte of this struct costs 293 KiB per resident chunk
 * - about 1.5 GiB for the 5 324 chunks the shipped radii settle at, on top of the meshes.
 *
 * The struct used to carry a second byte, a material id nothing ever read: the mesher, the
 * transition layer, ApplyEdit, the collision path and the vertex-colour path all work from Weight
 * alone (vertex colour comes from ComputeColor(), not from a material table). That byte therefore
 * doubled the whole voxel cache. If per-voxel materials are ever needed, add them as their own
 * opt-in grid (FVoxelMaterialGrid, allocated only by the generator that fills it) rather than a
 * second member here, so components that never use materials do not pay 293 KiB per chunk for one.
 */
struct FVoxel
{
    FVoxelWeight Weight = 0;

    FORCEINLINE bool IsSolid() const { return Weight < 0; }
};

namespace VoxelConfig
{
    static constexpr int32 ChunkSize = 64;                       // voxels per chunk edge (LOD0)
    static constexpr int32 ChunkStride = ChunkSize + 1;          // 65: sampling points of a chunk (corners included)
    static constexpr int32 PaddedStride = ChunkStride + 2;       // 67: ChunkStride plus a 1-voxel halo on each side
    static constexpr int32 PaddedOffset = 1;                     // index offset of the halo inside the padded array
    static constexpr float VoxelSize = 100.f;                    // cm per LOD0 voxel
}

/** Identifies one chunk: integer world position at LOD 0 plus the LOD (voxel size = VoxelSize << LOD). */
struct FChunkKey
{
    int32 X = 0, Y = 0, Z = 0;
    int32 LOD = 0;

    FChunkKey() = default;
    FChunkKey(int32 InX, int32 InY, int32 InZ, int32 InLOD = 0)
        : X(InX), Y(InY), Z(InZ), LOD(InLOD) {
    }

    bool operator==(const FChunkKey& O) const
    {
        return X == O.X && Y == O.Y && Z == O.Z && LOD == O.LOD;
    }
};
FORCEINLINE uint32 GetTypeHash(const FChunkKey& K)
{
    uint32 H = ::GetTypeHash(K.X);
    H = HashCombine(H, ::GetTypeHash(K.Y));
    H = HashCombine(H, ::GetTypeHash(K.Z));
    H = HashCombine(H, ::GetTypeHash(K.LOD));
    return H;
}

/** A single spherical edit brush: centre in world space, radius in cm, add (true) or carve (false). */
struct FVoxelEditTask
{
    FVector WorldPos = FVector::ZeroVector;
    float   Radius = 0.f;
    bool    bIsAdd = false;

    bool operator==(const FVoxelEditTask& O) const
    {
        return WorldPos.Equals(O.WorldPos, 0.01f)
            && FMath::IsNearlyEqual(Radius, O.Radius)
            && bIsAdd == O.bIsAdd;
    }
};
FORCEINLINE uint32 GetTypeHash(const FVoxelEditTask& T)
{
    uint32 H = GetTypeHash(T.WorldPos);
    H = HashCombine(H, GetTypeHash(T.Radius));
    H = HashCombine(H, GetTypeHash(T.bIsAdd ? 1u : 0u));
    return H;
}

/** One vegetation instance produced by the scatter pass (pure data, computed on the thread pool). */
struct FVegetationInstanceData
{
    FVector Location;
    FRotator Rotation;
    FVector Scale;
    int32 PlantId; // index into the component's VegetationConfigs array (0 = first species, 1 = second, ...)
};

/** Recorded modifications of one chunk: voxel coordinate -> new density weight. */
using FVoxelModificationMap = TMap<FIntVector, FVoxelWeight>;
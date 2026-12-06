// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "VoxelTypes.h"

struct FVoxelChunkData
{
    TArray<FVoxel> Voxels;       // PaddedStride^3 samples (67^3)
    TArray<float> SurfaceGrid;   // PaddedStride^2 samples (67^2): surface Z of every (ix, iy) column
    FVoxelChunkData()
    {
        const int32 N = VoxelConfig::PaddedStride;               // 67
        Voxels.SetNumUninitialized(N * N * N);
        FMemory::Memset(Voxels.GetData(), 0, Voxels.Num() * sizeof(FVoxel));

        SurfaceGrid.SetNumUninitialized(N * N);
        //FMemory::Memset(SurfaceGrid.GetData(), 0, SurfaceGrid.Num() * sizeof(float));
        
    }

    /**
     * Index of a voxel given chunk-local coordinates.
     * x, y, z are in [-1, ChunkSize + 1] (i.e. -1..65): the extra -1 / ChunkSize+1 layer is the
     * halo that lets a chunk read its 26 neighbours' border voxels without touching them.
     */
    FORCEINLINE int32 Index(int32 x, int32 y, int32 z) const
    {
        const int32 N = VoxelConfig::PaddedStride;
        return ((x + VoxelConfig::PaddedOffset) * N
            + (y + VoxelConfig::PaddedOffset)) * N
            + (z + VoxelConfig::PaddedOffset);
    }
    FORCEINLINE FVoxel& At(int32 x, int32 y, int32 z) { return Voxels[Index(x, y, z)]; }
    FORCEINLINE float& SurfaceAt(int32 ix, int32 iy)
    {
        return SurfaceGrid[ix * VoxelConfig::PaddedStride + iy];
    }
    FORCEINLINE float SurfaceAt(int32 ix, int32 iy) const
    {
        return SurfaceGrid[ix * VoxelConfig::PaddedStride + iy];
    }
    FORCEINLINE const FVoxel& At(int32 x, int32 y, int32 z) const { return Voxels[Index(x, y, z)]; }

    /**
     * Bytes this chunk's arrays actually hold.
     *
     * Reported by the streaming memory governor (VoxelTerrain.MemoryStats): the voxel cache is the
     * term that decides how many chunks a machine can keep resident, and it is sizeof(FVoxel) times
     * a fixed sample count, so it is worth printing next to the resident chunk count.
     */
    int64 GetAllocatedBytes() const
    {
        return (int64)Voxels.GetAllocatedSize() + (int64)SurfaceGrid.GetAllocatedSize();
    }
};
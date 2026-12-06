// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"

struct FVoxelMeshData
{
    TArray<FVector3f> Positions;
    TArray<FVector3f> Normals;
    TArray<FVector2f> UVs;
    TArray<FColor>    Colors;
    TArray<uint32>    Indices;
    //TArray<float> SurfaceHeights;  
    // World-space bounds already computed on the worker thread; the game thread only merges them
    FBox              Bounds = FBox(ForceInit);

    void Reset()
    {
        Positions.Reset();
        Normals.Reset();
        UVs.Reset();
        Colors.Reset();
        Indices.Reset();
        //SurfaceHeights.Reset();
        Bounds.Init();
    }

    int32 NumTriangles() const { return Indices.Num() / 3; }

    /**
     * Bytes the CPU-side copy of this chunk's mesh holds (12 B positions + 12 B normals + 8 B UVs +
     * 4 B colour per vertex, 4 B per index). The scene proxy owns a second, GPU-side copy; both are
     * counted by the streaming memory governor, because a resident chunk is resident twice.
     */
    int64 GetAllocatedBytes() const
    {
        return (int64)Positions.GetAllocatedSize()
            + (int64)Normals.GetAllocatedSize()
            + (int64)UVs.GetAllocatedSize()
            + (int64)Colors.GetAllocatedSize()
            + (int64)Indices.GetAllocatedSize();
    }
};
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
};
// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "VoxelChunkData.h"      // required: the mesher works on FVoxelChunkData
#include "VoxelMeshData.h"
class VOXELTERRAIN_API FTransvoxelMesher
{
public:
    // Streaming path: mesh the whole chunk
    static void GenerateRegular(const FVoxelChunkData& Chunk,
        float VoxelSize,
        int32 LOD,
        const FVector3f& ChunkWorldOrigin,
        FVoxelMeshData& Out);

    // Editing path: rebuild only the cell range that changed
    static void GenerateRegularPartial(
        const FVoxelChunkData& Chunk,
        float VoxelSize,
        const FVector3f& ChunkWorldOrigin,
        const FIntVector& CellMin,
        const FIntVector& CellMax,
        FVoxelMeshData& InOut);
};
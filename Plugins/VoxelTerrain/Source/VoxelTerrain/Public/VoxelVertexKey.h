// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"

/**
 * Vertex / edge identity keys shared by the watertight check, the shading passes and the seam census.
 *
 * Moved out of the anonymous namespace of VoxelTerrainComponent.cpp (where the watertight check kept
 * them) because FTransvoxelMesher has to weld normals by the same identity: the regular cells of a
 * chunk and the transition slab of that same chunk write the *same* FVector3f into two different
 * vertex slots, and the only way to notice that is to look at the bits.
 *
 * Kept file scope rather than local in each user because MSVC will not resolve a friend GetTypeHash
 * declared inside a local class from another local class (error C4813 / C2689); that is a compiler
 * fact and not something worth rediscovering.
 */

/**
 * Bit pattern of a stored vertex position, used as the identity of a vertex.
 *
 * Bits rather than values: the watertight contract is bitwise, and a vertex a chunk shares with its
 * neighbour is one rounding of one double written by both sides (see VoxelLOD::L0Global /
 * VoxelLOD::LatticeCrossPoint). Two positions that differ by one float ulp are two different keys
 * here, which is exactly what a crack is.
 */
struct FVertexPosKey
{
    uint32 X = 0;
    uint32 Y = 0;
    uint32 Z = 0;

    static FVertexPosKey From(const FVector3f& P)
    {
        FVertexPosKey K;
        K.X = FMath::AsUInt(P.X);
        K.Y = FMath::AsUInt(P.Y);
        K.Z = FMath::AsUInt(P.Z);
        return K;
    }

    FORCEINLINE bool operator==(const FVertexPosKey& Other) const
    {
        return X == Other.X && Y == Other.Y && Z == Other.Z;
    }

    FORCEINLINE bool operator!=(const FVertexPosKey& Other) const
    {
        return !(*this == Other);
    }

    // A canonical order for an undirected edge: the same pair seen from either end gets the same key.
    // Also the total order the sort-based normal weld groups equal positions with.
    FORCEINLINE bool operator<(const FVertexPosKey& Other) const
    {
        return X != Other.X ? X < Other.X : (Y != Other.Y ? Y < Other.Y : Z < Other.Z);
    }

    friend uint32 GetTypeHash(const FVertexPosKey& K)
    {
        // Bit-exact lattice positions differ in the high mantissa bits and are often zero in the low
        // ones, and HashCombine mixes mostly the low ones, so each component is scrambled first.
        const uint32 H = HashCombine(HashCombine(K.X * 0x9E3779B9u, K.Y * 0x85EBCA6Bu), K.Z * 0xC2B2AE35u);
        return H ^ (H >> 16);
    }
};

/** Undirected triangle edge key: the two endpoint positions, canonically ordered. */
struct FEdgePosKey
{
    FVertexPosKey A;
    FVertexPosKey B;

    FORCEINLINE bool operator==(const FEdgePosKey& Other) const
    {
        return A == Other.A && B == Other.B;
    }

    friend uint32 GetTypeHash(const FEdgePosKey& K)
    {
        return HashCombine(GetTypeHash(K.A), GetTypeHash(K.B));
    }
};

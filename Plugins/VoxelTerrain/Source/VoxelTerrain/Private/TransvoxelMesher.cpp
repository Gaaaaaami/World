// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "TransvoxelMesher.h"
#include "Transvoxel.h"
#include "HAL/IConsoleManager.h"
#include "VoxelVertexKey.h"   // FVertexPosKey: the identity a welded normal is shared between two vertices

namespace
{
    // ============================ 角点定义 ============================
    // 与 Transvoxel regularVertexData 的低字节端点一致：
    // 0:(0,0,0) 1:(1,0,0) 2:(0,1,0) 3:(1,1,0)
    // 4:(0,0,1) 5:(1,0,1) 6:(0,1,1) 7:(1,1,1)
    const FIntVector CornerOffsets[8] = {
        {0,0,0}, {1,0,0}, {0,1,0}, {1,1,0},
        {0,0,1}, {1,0,1}, {0,1,1}, {1,1,1}
    };

    // ============================ 顶点颜色（可选，未使用）============================

    FColor ComputeColor(const FVector3f& WorldPos, const FVector3f& Normal)
    {
        constexpr float BiomeFreq = 0.000001f;

        // ---- 分界（按你的实际地形高度再微调）----
        constexpr float SoilGrassBoundary = 2000.f;  // 草/土 分界，往下拉了 500
        constexpr float RockSoilBoundary = 800.f;   // 土/岩 分界

        // ---- 窄过渡带 ----
        constexpr float HeightBlendHalf = 60.f;      // 高度过渡总宽 120cm
        constexpr float BiomeBlendHalf = 0.05f;     // 横向噪声阈值带

        const FColor Forest(0, 200, 0);
        const FColor Desert(220, 180, 80);
        const FColor Soil(125, 95, 60);
        const FColor Rock(115, 115, 125);

        const FVector2D P2D((double)WorldPos.X, (double)WorldPos.Y);
        const float N = FMath::PerlinNoise2D(P2D * BiomeFreq);
        const float z = WorldPos.Z;

        // ---- 横向：森林 <-> 沙地（窄过渡）----
        const float sBiome = FMath::SmoothStep(-BiomeBlendHalf, BiomeBlendHalf, N);
        const FVector3f surfaceCol = FMath::Lerp(
            FVector3f(Forest.R, Forest.G, Forest.B),
            FVector3f(Desert.R, Desert.G, Desert.B),
            sBiome);

        // ---- 纵向：岩石 -> 土 -> 地表（窄过渡）----
        const float wSoil = FMath::SmoothStep(RockSoilBoundary - HeightBlendHalf,
            RockSoilBoundary + HeightBlendHalf, z);
        const float wGrass = FMath::SmoothStep(SoilGrassBoundary - HeightBlendHalf,
            SoilGrassBoundary + HeightBlendHalf, z);

        FVector3f C(Rock.R, Rock.G, Rock.B);
        C = FMath::Lerp(C, FVector3f(Soil.R, Soil.G, Soil.B), wSoil);
        C = FMath::Lerp(C, surfaceCol, wGrass);

        return FColor(
            (uint8)FMath::Clamp(FMath::RoundToInt(C.X), 0, 255),
            (uint8)FMath::Clamp(FMath::RoundToInt(C.Y), 0, 255),
            (uint8)FMath::Clamp(FMath::RoundToInt(C.Z), 0, 255),
            255);
    }


    // 注意：增加了一个 SurfaceHeight 参数（当前XY的地表最高点）
#define COMPUTECOLOR_FADE
#ifdef COMPUTECOLOR_FADE 

    FColor ComputeColor(const FVector3f& WorldPos, const FVector3f& Normal, float SurfaceHeight)
    {
        // 主频：特征尺度约 2km（上一版 500m 的 4 倍）
        constexpr float BiomeFreq = 0.000005f;

        float Depth = SurfaceHeight - WorldPos.Z;
        Depth = FMath::Max(0.f, Depth);

        constexpr float GrassDepth = 10.f;
        constexpr float SoilDepth = 500.f;
        constexpr float GrassBlend = 3.f;
        constexpr float SoilBlend = 20.f;

        // 与 BiomeFreq 同比收窄（保持 BiomeBlend / BiomeFreq ≈ 150）
        constexpr float BiomeBlend = BiomeFreq * 1200.f;        // WidthCm 是半宽


        const FColor Forest(0, 200, 0);
        const FColor Desert(220, 180, 80);
        const FColor Soil(125, 95, 60);
        const FColor Rock(115, 115, 125);

        const FVector2D P2D((double)WorldPos.X, (double)WorldPos.Y);

        // 大块群系 + 小尺度碎斑（200m 尺度，权重 0.25）
        const float N = FMath::PerlinNoise2D(P2D * BiomeFreq)
            + 0.25f * FMath::PerlinNoise2D(P2D * (BiomeFreq * 10.f));

        const float sBiome = FMath::SmoothStep(-BiomeBlend, BiomeBlend, N);
        FVector3f C = FMath::Lerp(
            FVector3f(Forest.R, Forest.G, Forest.B),
            FVector3f(Desert.R, Desert.G, Desert.B), sBiome);

        const float wGrass = FMath::SmoothStep(GrassDepth - GrassBlend, GrassDepth + GrassBlend, Depth);
        const float wSoil = FMath::SmoothStep(SoilDepth - SoilBlend, SoilDepth + SoilBlend, Depth);

        C = FMath::Lerp(C, FVector3f(Soil.R, Soil.G, Soil.B), wGrass);
        C = FMath::Lerp(C, FVector3f(Rock.R, Rock.G, Rock.B), wSoil);

        return FColor(
            (uint8)FMath::Clamp(FMath::RoundToInt(C.X), 0, 255),
            (uint8)FMath::Clamp(FMath::RoundToInt(C.Y), 0, 255),
            (uint8)FMath::Clamp(FMath::RoundToInt(C.Z), 0, 255),
            255);
    }

#else
    FColor ComputeColor(const FVector3f& WorldPos, const FVector3f& Normal, float SurfaceHeight)
    {
        // 特征尺度约 100m，可见范围内会有多个噪声周期
        constexpr float BiomeFreq = 0.0001f;

        float Depth = SurfaceHeight - WorldPos.Z;
        Depth = FMath::Max(0.f, Depth);

        constexpr float GrassDepth = 10.f;
        constexpr float SoilDepth = 500.f;

        const FColor Forest(0, 200, 0);
        const FColor Desert(220, 180, 80);
        const FColor Soil(125, 95, 60);
        const FColor Rock(115, 115, 125);

        const FVector2D P2D((double)WorldPos.X, (double)WorldPos.Y);
        const float N = FMath::PerlinNoise2D(P2D * BiomeFreq);

        FVector3f C = (N > 0.f)
            ? FVector3f(Desert.R, Desert.G, Desert.B)
            : FVector3f(Forest.R, Forest.G, Forest.B);

        if (Depth > GrassDepth)
        {
            C = FVector3f(Soil.R, Soil.G, Soil.B);
        }
        if (Depth > SoilDepth)
        {
            C = FVector3f(Rock.R, Rock.G, Rock.B);
        }

        return FColor(
            (uint8)FMath::Clamp(FMath::RoundToInt(C.X), 0, 255),
            (uint8)FMath::Clamp(FMath::RoundToInt(C.Y), 0, 255),
            (uint8)FMath::Clamp(FMath::RoundToInt(C.Z), 0, 255),
            255);
    }
#endif
}

// Exported wrapper so the transition mesher (TransvoxelTransition.cpp) shares this ramp.
FColor ComputeVoxelVertexColor(const FVector3f& WorldPos, const FVector3f& Normal, float SurfaceHeight)
{
    return ComputeColor(WorldPos, Normal, SurfaceHeight);
}

// =====================================================================================
// Shading normals
//
// Everything below is the replacement for "sample the density field and call the finite
// difference a normal". The triangles are the geometry; the normal now comes out of them.
// =====================================================================================

// 0 = face normals (default), 1 = flat face normals, 2 = the old density gradient,
// 3 = face normals welded by position (see EVoxelNormalSource::FaceNormalWelded).
static TAutoConsoleVariable<int32> CVoxelNormalSource(
    TEXT("VoxelTerrain.NormalSource"),
    (int32)EVoxelNormalSource::FaceNormal,
    TEXT("Where FTransvoxelMesher takes the shading normals of a chunk:\n")
    TEXT("  0 face normals (default) - area-weighted average of the planes of the triangles that use the vertex\n")
    TEXT("  1 flat face normals      - one normal per triangle, every triangle gets its own three vertices\n")
    TEXT("  2 density gradient       - the old finite difference of the density field (the banded / zebra shading)\n")
    TEXT("  3 face normals, welded   - as 0, but a vertex shares its vote with every vertex on the same position\n")
    TEXT("Only chunks meshed after the change follow the new value; VoxelTerrain.RebuildChunks re-meshes everything resident."),
    ECVF_Default);

/**
 * Which grouping the welded normal source uses to find the vertices that share a position. Both
 * write bitwise identical normals - each accumulates a position's votes in ascending vertex-index
 * order - so this only selects the cost, which is the thing that has to be measured.
 */
static TAutoConsoleVariable<int32> CVoxelNormalWeld(
    TEXT("VoxelTerrain.NormalWeld"),
    (int32)EVoxelNormalWeldMethod::Hash,
    TEXT("How VoxelTerrain.NormalSource 3 groups the vertices that share a position:\n")
    TEXT("  0 hash - one accumulator per distinct position, found while walking the vertices\n")
    TEXT("  1 sort - vertex indices sorted by position key, then one scan over each run of equal keys\n")
    TEXT("Both write the same numbers; VoxelTerrain.MeshDiag reports the time and the peak of each."),
    ECVF_Default);

EVoxelNormalSource FTransvoxelMesher::GetNormalSource()
{
    const int32 Value = CVoxelNormalSource.GetValueOnAnyThread();
    if (Value == (int32)EVoxelNormalSource::FlatFaceNormal) return EVoxelNormalSource::FlatFaceNormal;
    if (Value == (int32)EVoxelNormalSource::DensityGradient) return EVoxelNormalSource::DensityGradient;
    if (Value == (int32)EVoxelNormalSource::FaceNormalWelded) return EVoxelNormalSource::FaceNormalWelded;
    return EVoxelNormalSource::FaceNormal;
}

EVoxelNormalWeldMethod FTransvoxelMesher::GetNormalWeldMethod()
{
    const int32 Value = CVoxelNormalWeld.GetValueOnAnyThread();
    if (Value == (int32)EVoxelNormalWeldMethod::Sort) return EVoxelNormalWeldMethod::Sort;
    return EVoxelNormalWeldMethod::Hash;
}

void FTransvoxelMesher::SetNormalSource(EVoxelNormalSource InSource)
{
    if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("VoxelTerrain.NormalSource")))
    {
        Var->Set((int32)InSource);
    }
}

/**
 * Plane normal of one emitted triangle, deliberately NOT normalised: its length is twice the
 * triangle area, which is exactly the weight a vertex normal should be voted with, so the sum
 * below is area weighted and a sliver kept only to close an LOD seam cannot outvote the real
 * triangles around a vertex.
 *
 * The operand order is the delicate part. Every path emits the front side of the surface - the
 * regular mesher writes (I0, I2, I1), the transition mesher writes (I0, I2, I1) when the table's
 * flip bit is set and (I0, I1, I2) when it is not - and the density is negative inside the solid,
 * so the front side is the side the weight grows towards. Cross(P1 - P0, P2 - P0) over that order
 * points *into* the solid (single corner cut out of a cell: the emitted triangle is
 * (0.5,0,0) (0,0,0.5) (0,0.5,0), whose cross product is (-1,-1,-1) while the cut faces +(1,1,1));
 * VoxelTerrain.NormalCheck measured the same thing on the shipped terrain, ~140 deg between the
 * stored normals and Cross(P1 - P0, P2 - P0). Swapping the operands is what makes this one point
 * out of the surface.
 */
static FORCEINLINE FVector3f VoxelFaceNormal(const FVector3f& P0, const FVector3f& P1, const FVector3f& P2)
{
    return FVector3f::CrossProduct(P2 - P0, P1 - P0);
}

/**
 * The vote accumulation both shading passes run, shared on purpose: the welded pass and the plain
 * one then start from bitwise the same numbers, so anything a comparison of the two shows is the
 * welding and nothing else.
 *
 * A vote is the un-normalised plane normal of the triangle (see VoxelFaceNormal): its length is
 * twice the triangle area, which is the weight a vertex normal should be voted with.
 */
static void AccumulateFaceNormalVotes(FVoxelMeshData& Mesh, int32 FirstIndex)
{
    const int32 NumVerts = Mesh.Positions.Num();
    const int32 NumIndices = Mesh.Indices.Num();
    const FVector3f* Positions = Mesh.Positions.GetData();
    const uint32* Indices = Mesh.Indices.GetData();
    FVector3f* Normals = Mesh.Normals.GetData();

    for (int32 i = FirstIndex; i + 2 < NumIndices; i += 3)
    {
        const int32 A = (int32)Indices[i + 0];
        const int32 B = (int32)Indices[i + 1];
        const int32 C = (int32)Indices[i + 2];
        if ((uint32)A >= (uint32)NumVerts || (uint32)B >= (uint32)NumVerts || (uint32)C >= (uint32)NumVerts)
        {
            continue;
        }

        const FVector3f Face = VoxelFaceNormal(Positions[A], Positions[B], Positions[C]);
        if (Face.SizeSquared() < 1e-12f)
        {
            continue;   // collapsed layer: three coincident or collinear crossings, no plane
        }

        Normals[A] += Face;
        Normals[B] += Face;
        Normals[C] += Face;
    }
}

/**
 * Unit length in place. The degenerate case keeps the fallback the plain pass uses, so a vertex
 * with only degenerate triangles around it is shaded the same way whichever pass ran.
 */
static FORCEINLINE void NormalizeFaceNormal(FVector3f& N)
{
    const float LenSq = N.SizeSquared();
    if (LenSq < 1e-12f)
    {
        // Only degenerate triangles around this vertex: no plane to average, keep the old
        // up fallback instead of normalising float noise into a random direction.
        N = FVector3f(0.f, 0.f, 1.f);
        return;
    }
    N *= 1.0f / FMath::Sqrt(LenSq);
}

void FTransvoxelMesher::ApplyFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex)
{
    const int32 NumVerts = Mesh.Positions.Num();
    const int32 NumIndices = Mesh.Indices.Num();
    if (NumVerts == 0 || NumIndices < 3)
    {
        return;
    }

    FirstIndex = FMath::Clamp(FirstIndex, 0, NumIndices);
    FirstVertex = FMath::Clamp(FirstVertex, 0, NumVerts);
    if (Mesh.Normals.Num() < NumVerts)
    {
        Mesh.Normals.SetNumUninitialized(NumVerts);
    }

    FVector3f* Normals = Mesh.Normals.GetData();

    FMemory::Memzero(Normals + FirstVertex, sizeof(FVector3f) * (NumVerts - FirstVertex));

    AccumulateFaceNormalVotes(Mesh, FirstIndex);

    for (int32 v = FirstVertex; v < NumVerts; ++v)
    {
        NormalizeFaceNormal(Normals[v]);
    }
}

void FTransvoxelMesher::ApplyFaceNormalsWelded(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex, EVoxelNormalWeldMethod Method)
{
    const int32 NumVerts = Mesh.Positions.Num();
    const int32 NumIndices = Mesh.Indices.Num();
    if (NumVerts == 0 || NumIndices < 3)
    {
        return;
    }

    FirstIndex = FMath::Clamp(FirstIndex, 0, NumIndices);
    FirstVertex = FMath::Clamp(FirstVertex, 0, NumVerts);
    if (Mesh.Normals.Num() < NumVerts)
    {
        Mesh.Normals.SetNumUninitialized(NumVerts);
    }

    if (Method == EVoxelNormalWeldMethod::Auto)
    {
        Method = GetNormalWeldMethod();
    }

    FVector3f* Normals = Mesh.Normals.GetData();
    const FVector3f* Positions = Mesh.Positions.GetData();
    const int32 WeldCount = NumVerts - FirstVertex;

    FMemory::Memzero(Normals + FirstVertex, sizeof(FVector3f) * (NumVerts - FirstVertex));
    AccumulateFaceNormalVotes(Mesh, FirstIndex);

    if (Method == EVoxelNormalWeldMethod::Hash)
    {
        // thread_local because meshing runs on the thread pool: this is per-thread scratch reused
        // from chunk to chunk, not state shared between them.
        //
        // The capacity is tracked here rather than asked for per call because TArray::Empty(N)
        // resizes the allocation to exactly N: Empty(WeldCount) on every chunk would free and
        // re-take the table whenever a chunk is smaller than the one before it.
        static thread_local TMap<FVertexPosKey, FVector3f> Sums;
        static thread_local int32 WeldCapacity = 0;

        if (WeldCapacity < WeldCount)
        {
            WeldCapacity = WeldCount;
        }
        Sums.Empty(WeldCapacity);
        Sums.Reserve(WeldCapacity);

        // Accumulated in ascending vertex order, which is also the order the sort variant uses.
        // Not incidental: floating point addition is not associative, and the two variants are only
        // comparable - and the shading only reproducible - while both sum in one fixed order.
        for (int32 v = FirstVertex; v < NumVerts; ++v)
        {
            Sums.FindOrAdd(FVertexPosKey::From(Positions[v])) += Normals[v];
        }

        for (auto& Pair : Sums)
        {
            NormalizeFaceNormal(Pair.Value);
        }

        // One position, one number. Every slot of a welded position gets the same value written to
        // it, so the two sides of the seam cannot disagree even in the last bit.
        for (int32 v = FirstVertex; v < NumVerts; ++v)
        {
            const FVector3f* Sum = Sums.Find(FVertexPosKey::From(Positions[v]));
            Normals[v] = Sum ? *Sum : FVector3f(0.f, 0.f, 1.f);
        }
        return;
    }

    // The same groups, found by ordering the vertex slots by their position key instead of hashing.
    struct FWeldEntry
    {
        FVertexPosKey Key;
        int32 Vertex = 0;
    };

    static thread_local TArray<FWeldEntry> Entries;

    Entries.SetNumUninitialized(WeldCount, EAllowShrinking::No);
    for (int32 i = 0; i < WeldCount; ++i)
    {
        const int32 v = FirstVertex + i;
        Entries[i].Key = FVertexPosKey::From(Positions[v]);
        Entries[i].Vertex = v;
    }

    // Position key first, vertex slot second. The tie-break is not decoration: it fixes the order
    // the votes are added in, which is what makes this sum bitwise equal to the hash variant's.
    Entries.Sort([](const FWeldEntry& A, const FWeldEntry& B)
    {
        if (!(A.Key == B.Key)) return A.Key < B.Key;
        return A.Vertex < B.Vertex;
    });

    for (int32 i = 0; i < WeldCount;)
    {
        const FVertexPosKey& Key = Entries[i].Key;
        int32 j = i + 1;
        while (j < WeldCount && Entries[j].Key == Key)
        {
            ++j;
        }

        FVector3f Sum = FVector3f::ZeroVector;
        for (int32 k = i; k < j; ++k)
        {
            Sum += Normals[Entries[k].Vertex];
        }
        NormalizeFaceNormal(Sum);
        for (int32 k = i; k < j; ++k)
        {
            Normals[Entries[k].Vertex] = Sum;
        }

        i = j;
    }
}

void FTransvoxelMesher::ApplyFlatFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex)
{
    const int32 NumIndices = Mesh.Indices.Num();
    const int32 NumTris = NumIndices / 3;
    if (NumTris == 0)
    {
        return;
    }

    const int32 FirstTri = FMath::Clamp(FirstIndex / 3, 0, NumTris);
    const int32 SplitTris = NumTris - FirstTri;
    if (SplitTris <= 0)
    {
        return;
    }

    const int32 OldVerts = Mesh.Positions.Num();

    // Space for three vertices per split triangle; the crossings those triangles used to share
    // are dropped at the end of this function, so the peak is temporary.
    Mesh.Positions.SetNumUninitialized(OldVerts + SplitTris * 3, EAllowShrinking::No);
    Mesh.Normals.SetNumUninitialized(OldVerts + SplitTris * 3, EAllowShrinking::No);
    Mesh.UVs.SetNumUninitialized(OldVerts + SplitTris * 3, EAllowShrinking::No);
    Mesh.Colors.SetNumUninitialized(OldVerts + SplitTris * 3, EAllowShrinking::No);

    // Pointers after every resize.
    FVector3f* Pos = Mesh.Positions.GetData();
    FVector3f* Nrm = Mesh.Normals.GetData();
    FVector2f* UV = Mesh.UVs.GetData();
    FColor* Col = Mesh.Colors.GetData();
    uint32* Idx = Mesh.Indices.GetData();

    int32 Write = OldVerts;
    for (int32 t = FirstTri; t < NumTris; ++t)
    {
        uint32* Tri = Idx + t * 3;
        const int32 V0 = (int32)Tri[0];
        const int32 V1 = (int32)Tri[1];
        const int32 V2 = (int32)Tri[2];
        if ((uint32)V0 >= (uint32)OldVerts || (uint32)V1 >= (uint32)OldVerts || (uint32)V2 >= (uint32)OldVerts)
        {
            continue;
        }

        FVector3f N = VoxelFaceNormal(Pos[V0], Pos[V1], Pos[V2]);
        const float LenSq = N.SizeSquared();
        if (LenSq < 1e-12f)
        {
            N = FVector3f(0.f, 0.f, 1.f);   // collapsed layer: no plane to take a normal from
        }
        else
        {
            N *= 1.0f / FMath::Sqrt(LenSq);
        }

        const int32 Base = Write;
        Pos[Base + 0] = Pos[V0]; UV[Base + 0] = UV[V0]; Col[Base + 0] = Col[V0]; Nrm[Base + 0] = N;
        Pos[Base + 1] = Pos[V1]; UV[Base + 1] = UV[V1]; Col[Base + 1] = Col[V1]; Nrm[Base + 1] = N;
        Pos[Base + 2] = Pos[V2]; UV[Base + 2] = UV[V2]; Col[Base + 2] = Col[V2]; Nrm[Base + 2] = N;
        Write += 3;

        Tri[0] = (uint32)Base;
        Tri[1] = (uint32)(Base + 1);
        Tri[2] = (uint32)(Base + 2);
    }

    const int32 SplitVerts = Write - OldVerts;

    // Which of the old crossings is still referenced? Everything that was retargeted above now
    // points into [OldVerts, OldVerts + SplitVerts), so anything still pointing below OldVerts is
    // a triangle this pass left alone.
    static thread_local TArray<uint8> UsedFlag;
    static thread_local TArray<int32> OldToNew;
    if (UsedFlag.Num() < OldVerts) UsedFlag.SetNumUninitialized(OldVerts);
    if (OldToNew.Num() < OldVerts) OldToNew.SetNumUninitialized(OldVerts);
    uint8* Used = UsedFlag.GetData();
    int32* Remap = OldToNew.GetData();
    FMemory::Memset(Used, 0, OldVerts);

    for (int32 i = 0; i < NumIndices; ++i)
    {
        const uint32 Ref = Idx[i];
        if (Ref < (uint32)OldVerts) Used[Ref] = 1;
    }

    int32 Survivors = 0;
    for (int32 v = 0; v < OldVerts; ++v)
    {
        Remap[v] = Used[v] ? Survivors++ : -1;
    }

    // Move the survivors down (the write cursor never passes the read cursor) and the split block
    // down behind them - destination below source, so Memmove.
    for (int32 v = 0; v < OldVerts; ++v)
    {
        if (!Used[v]) continue;
        const int32 D = Remap[v];
        if (D != v)
        {
            Pos[D] = Pos[v];
            Nrm[D] = Nrm[v];
            UV[D] = UV[v];
            Col[D] = Col[v];
        }
    }
    if (Survivors < OldVerts && SplitVerts > 0)
    {
        FMemory::Memmove(Pos + Survivors, Pos + OldVerts, sizeof(FVector3f) * SplitVerts);
        FMemory::Memmove(Nrm + Survivors, Nrm + OldVerts, sizeof(FVector3f) * SplitVerts);
        FMemory::Memmove(UV + Survivors, UV + OldVerts, sizeof(FVector2f) * SplitVerts);
        FMemory::Memmove(Col + Survivors, Col + OldVerts, sizeof(FColor) * SplitVerts);
    }

    for (int32 i = 0; i < NumIndices; ++i)
    {
        uint32& Ref = Idx[i];
        Ref = (Ref < (uint32)OldVerts) ? (uint32)Remap[Ref] : (uint32)((int32)Ref - OldVerts + Survivors);
    }

    const int32 FinalVerts = Survivors + SplitVerts;
    Mesh.Positions.SetNum(FinalVerts, EAllowShrinking::No);
    Mesh.Normals.SetNum(FinalVerts, EAllowShrinking::No);
    Mesh.UVs.SetNum(FinalVerts, EAllowShrinking::No);
    Mesh.Colors.SetNum(FinalVerts, EAllowShrinking::No);
}

// ============================ GenerateRegular ============================
//
// Regular cells of one chunk, at that chunk's own LOD.
//
// When TransitionMask is not zero the chunk borders finer chunks on those faces. The
// outermost cell layer is KEPT - never skipped - but its boundary lattice points are moved
// onto the half-resolution plane and their weights are taken from the fine face samples, so
// that layer's outer face coincides exactly with the transition layer produced by
// GenerateTransitionFace and with the fine chunk on the far side of the plane. That is
// rules 3 - 5 of the policy documented in VoxelLODUtil.h; Tools/tv_lod3.py::generate_regular
// is the exact arithmetic proof.
void FTransvoxelMesher::GenerateRegular(const FVoxelChunkData& Chunk,
    float VoxelSize,
    int32 LOD,
    uint8 TransitionMask,
    const VoxelLOD::FTransitionFaceData* FineFaces,
    const FIntVector& ChunkOriginL0,
    FVoxelMeshData& Out)
{
    Out.Reset();

    // Preallocate for a typical surface chunk (avoids 10+ TArray reallocations)
    Out.Positions.Reserve(4096);
    Out.Normals.Reserve(4096);
    Out.UVs.Reserve(4096);
    Out.Indices.Reserve(8192);
    Out.Colors.Reserve(4096);

    const int32 ChunkN = VoxelConfig::ChunkSize;      // 64 cells per chunk edge, at any LOD
    const int32 EdgeN = VoxelConfig::ChunkStride;     // 65: cell corner / edge cache lattice
    const int32 PaddedN = VoxelConfig::PaddedStride;  // 67: chunk + halo
    const int32 PaddedNN = PaddedN * PaddedN;         // 4489

    const int32 Step = VoxelLOD::Step(LOD);
    const float WorldStep = VoxelSize * (float)Step;  // one coarse cell edge in cm

    // Read once per chunk: a chunk must not switch normal source half way through.
    const EVoxelNormalSource NormalSource = GetNormalSource();

    // A chunk only has plane data when it has fine neighbours; without it the pure lattice
    // path is used and LOD0 streaming is byte for byte the old behaviour.
    const bool bUsePlaneWeights = (LOD > 0 && TransitionMask != 0 && FineFaces != nullptr);

    const float* SurfaceGridData = Chunk.SurfaceGrid.GetData();

    // EdgeCache is reused per thread (allocated once). Edge start coordinates run 0..ChunkN-1,
    // so EdgeN = ChunkStride is enough; 3 edges per cell corner.
    static thread_local TArray<int32> EdgeCache;
    const int32 Required = EdgeN * EdgeN * EdgeN * 3;
    if (EdgeCache.Num() < Required)
    {
        EdgeCache.SetNumUninitialized(Required);
    }
    FMemory::Memset(EdgeCache.GetData(), 0xFF, Required * sizeof(int32));
    int32* EdgeCacheData = EdgeCache.GetData();

    // VoxelsBase points straight at the voxel array (offsets use PaddedNN / PaddedN)
    const FVoxel* VoxelsBase = Chunk.Voxels.GetData();

    // Corner lattice indices of the current cell, in chunk-local coarse lattice units.
    int32 Lat[8][3];

    for (int32 x = 0; x < ChunkN; ++x)
    {
        for (int32 y = 0; y < ChunkN; ++y)
        {
            for (int32 z = 0; z < ChunkN; ++z)
            {
                // cell base index only computed once (instead of 8 Chunk.At calls)
                // Index(x, y, z) = (x+1)*PaddedNN + (y+1)*PaddedN + (z+1)
                const int32 BaseIdx = (x + 1) * PaddedNN + (y + 1) * PaddedN + (z + 1);

                int8 W[8];
                const bool bBoundaryCell = (x == 0 || x == ChunkN - 1 ||
                    y == 0 || y == ChunkN - 1 ||
                    z == 0 || z == ChunkN - 1);

                if (bUsePlaneWeights && bBoundaryCell)
                {
                    // Boundary layer of a chunk that has fine neighbours: a corner sitting on a
                    // transitioned plane uses the high-resolution value, which is the value the
                    // transition layer and the fine chunk use for the very same lattice point.
                    Lat[0][0] = x;     Lat[0][1] = y;     Lat[0][2] = z;
                    Lat[1][0] = x + 1; Lat[1][1] = y;     Lat[1][2] = z;
                    Lat[2][0] = x;     Lat[2][1] = y + 1; Lat[2][2] = z;
                    Lat[3][0] = x + 1; Lat[3][1] = y + 1; Lat[3][2] = z;
                    Lat[4][0] = x;     Lat[4][1] = y;     Lat[4][2] = z + 1;
                    Lat[5][0] = x + 1; Lat[5][1] = y;     Lat[5][2] = z + 1;
                    Lat[6][0] = x;     Lat[6][1] = y + 1; Lat[6][2] = z + 1;
                    Lat[7][0] = x + 1; Lat[7][1] = y + 1; Lat[7][2] = z + 1;

                    for (int32 k = 0; k < 8; ++k)
                    {
                        int8 PlaneWeight;
                        if (VoxelLOD::PlaneWeight(*FineFaces, Lat[k], TransitionMask, LOD, PlaneWeight))
                        {
                            W[k] = PlaneWeight;
                        }
                        else
                        {
                            const int32 Off = CornerOffsets[k].X * PaddedNN
                                + CornerOffsets[k].Y * PaddedN + CornerOffsets[k].Z;
                            W[k] = VoxelsBase[BaseIdx + Off].Weight;
                        }
                    }
                }
                else
                {
                    // 8 corners addressed by offset (no multiplication)
                    W[0] = VoxelsBase[BaseIdx].Weight;
                    W[1] = VoxelsBase[BaseIdx + PaddedNN].Weight;
                    W[2] = VoxelsBase[BaseIdx + PaddedN].Weight;
                    W[3] = VoxelsBase[BaseIdx + PaddedNN + PaddedN].Weight;
                    W[4] = VoxelsBase[BaseIdx + 1].Weight;
                    W[5] = VoxelsBase[BaseIdx + PaddedNN + 1].Weight;
                    W[6] = VoxelsBase[BaseIdx + PaddedN + 1].Weight;
                    W[7] = VoxelsBase[BaseIdx + PaddedNN + PaddedN + 1].Weight;
                }

                // Case index by bit tricks (instead of a loop)
                const uint32 Case =
                    ((W[0] < 0) ? 0x01u : 0u) |
                    ((W[1] < 0) ? 0x02u : 0u) |
                    ((W[2] < 0) ? 0x04u : 0u) |
                    ((W[3] < 0) ? 0x08u : 0u) |
                    ((W[4] < 0) ? 0x10u : 0u) |
                    ((W[5] < 0) ? 0x20u : 0u) |
                    ((W[6] < 0) ? 0x40u : 0u) |
                    ((W[7] < 0) ? 0x80u : 0u);

                if (Case == 0 || Case == 255) continue;

                const uint8 Class = regularCellClass[Case];
                const RegularCellData& CD = regularCellData[Class];
                const unsigned short* VD = regularVertexData[Case];

                int32 VertexIndices[12];
                int32 VCount = 0;

                for (int v = 0; v < 12; ++v)
                {
                    const unsigned short Entry = VD[v];
                    if (Entry == 0) break;

                    const int32 A = (Entry >> 4) & 0x0F;
                    const int32 B = Entry & 0x0F;
                    if (A >= 8 || B >= 8) continue;

                    const FIntVector& OA = CornerOffsets[A];
                    const FIntVector& OB = CornerOffsets[B];

                    const int32 StartX = x + FMath::Min(OA.X, OB.X);
                    const int32 StartY = y + FMath::Min(OA.Y, OB.Y);
                    const int32 StartZ = z + FMath::Min(OA.Z, OB.Z);

                    int32 Dir;
                    if (OA.X != OB.X)      Dir = 0;
                    else if (OA.Y != OB.Y) Dir = 1;
                    else                   Dir = 2;

                    const int32 EdgeIdxPos = ((StartX * EdgeN + StartY) * EdgeN + StartZ) * 3 + Dir;
                    int32& Cached = EdgeCacheData[EdgeIdxPos];

                    int32 GlobalIdx;
                    if (Cached >= 0)
                    {
                        GlobalIdx = Cached;
                    }
                    else
                    {
                        const int32 WA = (int32)W[A];
                        const int32 WB = (int32)W[B];

                        // Chunk-local coarse lattice indices of the two endpoints.
                        const int32 EA[3] = { x + OA.X, y + OA.Y, z + OA.Z };
                        const int32 EB[3] = { x + OB.X, y + OB.Y, z + OB.Z };
                        const double EA0[3] = { (double)EA[0], (double)EA[1], (double)EA[2] };
                        const double EB0[3] = { (double)EB[0], (double)EB[1], (double)EB[2] };

                        // ... and their positions in LOD0 voxels: primary on a plain boundary,
                        // secondary (moved inward) when every face at that point is transitioned.
                        int32 PA[3], PB[3];
                        VoxelLOD::LatticeLocalL0(EA[0], EA[1], EA[2], TransitionMask, LOD, PA);
                        VoxelLOD::LatticeLocalL0(EB[0], EB[1], EB[2], TransitionMask, LOD, PB);

                        // Lifted into the shared LOD0 lattice before the crossing is solved, exactly as
                        // the transition slab and the fine chunk on the far side do it: same lattice
                        // integers, same double, one rounding to float.
                        double PA0[3], PB0[3];
                        VoxelLOD::L0Global(PA, ChunkOriginL0, PA0);
                        VoxelLOD::L0Global(PB, ChunkOriginL0, PB0);

                        // LatticeCrossPoint rather than a parameter + lerp: the chunk on the other side
                        // of this edge names the same two endpoints the other way round, and only the
                        // barycentric form gives it the same float (see VoxelLODUtil.h).
                        const FVector3f AbsP = VoxelLOD::LatticeCrossPoint(PA0, PB0, WA, WB, (double)VoxelSize);

                        // Lattice-space position, used for the gradient and the surface lookup.
                        const FVector3f Lattice = VoxelLOD::LatticeCrossPoint(EA0, EB0, WA, WB);
                        const int32 xi = FMath::RoundToInt(Lattice.X);
                        const int32 yi = FMath::RoundToInt(Lattice.Y);
                        const int32 zi = FMath::RoundToInt(Lattice.Z);

                        // Legacy source only: ComputeGradient inlined (VoxelsBase uses PaddedNN /
                        // PaddedN). The face-normal pass needs no sample of the density field at
                        // all, so six scattered reads per crossing are skipped by default.
                        FVector3f Normal(0.f, 0.f, 1.f);
                        if (NormalSource == EVoxelNormalSource::DensityGradient)
                        {
                            const int32 CenterIdx = (xi + 1) * PaddedNN + (yi + 1) * PaddedN + (zi + 1);

                            const float dx = (float)VoxelsBase[CenterIdx + PaddedNN].Weight
                                - (float)VoxelsBase[CenterIdx - PaddedNN].Weight;
                            const float dy = (float)VoxelsBase[CenterIdx + PaddedN].Weight
                                - (float)VoxelsBase[CenterIdx - PaddedN].Weight;
                            const float dz = (float)VoxelsBase[CenterIdx + 1].Weight
                                - (float)VoxelsBase[CenterIdx - 1].Weight;

                            Normal = FVector3f(dx, dy, dz);
                            if (Normal.SizeSquared() < 1e-6f)
                                Normal = FVector3f(0, 0, 1);
                            else
                                Normal = Normal.GetSafeNormal();
                        }

                        const int32 pix = FMath::Clamp(xi + VoxelConfig::PaddedOffset, 0, PaddedN - 1);
                        const int32 piy = FMath::Clamp(yi + VoxelConfig::PaddedOffset, 0, PaddedN - 1);
                        const float GroundZ = SurfaceGridData[pix * PaddedN + piy];

                        GlobalIdx = Out.Positions.Num();
                        Out.Positions.Add(AbsP);
                        Out.Normals.Add(Normal);
                        Out.UVs.Add(FVector2f::ZeroVector);
                        // ComputeColor does not look at the normal today; the real shading normal of
                        // this vertex only exists after the pass at the bottom of this function.
                        // AbsP is already in the component's space, so it is the position the colour
                        // ramp and the world-aligned texture sampling want.
                        Out.Colors.Add(ComputeColor(AbsP, Normal, GroundZ));

                        Cached = GlobalIdx;
                    }

                    VertexIndices[VCount] = GlobalIdx;
                    ++VCount;
                }

                const int32 TCount = CD.GetTriangleCount();
                for (int32 t = 0; t < TCount; ++t)
                {
                    const int32 I0 = CD.vertexIndex[t * 3 + 0];
                    const int32 I1 = CD.vertexIndex[t * 3 + 1];
                    const int32 I2 = CD.vertexIndex[t * 3 + 2];

                    if (I0 >= VCount || I1 >= VCount || I2 >= VCount) continue;

                    const int32 V0 = VertexIndices[I0];
                    const int32 V1 = VertexIndices[I1];
                    const int32 V2 = VertexIndices[I2];

                    // Mirror of Tools/tv_lod3.py::dedupe: only a triangle whose vertices
                    // *coincide* is dropped.  Three collinear-but-distinct crossings still
                    // carry the seam edges (the coarse side spans them, the fine side
                    // subdivides them through a vertex), so dropping such a sliver tears.
                    const FVector3f& P0 = Out.Positions[V0];
                    const FVector3f& P1 = Out.Positions[V1];
                    const FVector3f& P2 = Out.Positions[V2];
                    if (V0 == V1 || V1 == V2 || V0 == V2) continue;
                    if (P0 == P1 || P1 == P2 || P0 == P2) continue;

                    Out.Indices.Add(V0);
                    Out.Indices.Add(V2);
                    Out.Indices.Add(V1);
                }
            }
        }
    }

    // Shading pass. The normal of a vertex now comes from the triangles that use it, never from a
    // finite difference of the density field.
    //
    // FaceNormalWelded is deliberately not run here: a welded normal has to be voted by the regular
    // cells and by the transition slab that is appended to this same buffer afterwards, so the pass
    // belongs at the end of the chunk. See the streaming task in VoxelTerrainComponent.cpp.
    if (NormalSource == EVoxelNormalSource::FlatFaceNormal)
    {
        ApplyFlatFaceNormals(Out, 0);
    }
    else if (NormalSource == EVoxelNormalSource::FaceNormal)
    {
        ApplyFaceNormals(Out, 0, 0);
    }
}

// Summed cost of the editing path, see FTransvoxelMesher::FPartialTimings. Edits are applied on
// the game thread, so this needs no synchronisation.
static FTransvoxelMesher::FPartialTimings GPartialTimings;

void FTransvoxelMesher::GenerateRegularPartial(
    const FVoxelChunkData& Chunk,
    float VoxelSize,
    const FVector3f& ChunkWorldOrigin,
    const FIntVector& ChunkOriginL0,
    const FIntVector& CellMin,
    const FIntVector& CellMax,
    FVoxelMeshData& InOut)
{
    // Cost accounting for VoxelTerrain.BenchEdit. The filter/re-mesh part is timed separately
    // from the shading pass because only the latter is a normal-source cost: the filter walks the
    // whole old index buffer and the shading pass walks the whole vertex buffer, so both grow with
    // the size of the chunk mesh no matter how small the edited box is.
    const double BenchT0 = FPlatformTime::Seconds();

    // 常量提取，避免循环内反复读取
    const EVoxelNormalSource NormalSource = GetNormalSource();
    const int32 PaddedN = VoxelConfig::PaddedStride;
    const int32 PaddedNN = PaddedN * PaddedN;
    const float InvVoxelSize = 1.0f / VoxelSize;
    // Only the filter that throws away the edited triangles needs the corner in cm: it maps the
    // stored world-space vertices back to cell indices. New crossings use ChunkOriginL0 instead,
    // because they have to agree with the neighbour chunk vertex for vertex.
    const float OffX = ChunkWorldOrigin.X;
    const float OffY = ChunkWorldOrigin.Y;
    const float OffZ = ChunkWorldOrigin.Z;

    const int32 ACellX = CellMax.X - CellMin.X + 1;
    const int32 ACellY = CellMax.Y - CellMin.Y + 1;
    const int32 ACellZ = CellMax.Z - CellMin.Z + 1;
    if (ACellX <= 0 || ACellY <= 0 || ACellZ <= 0) return;

    const int32 OldNumIndices = InOut.Indices.Num();
    const int32 OldNumVerts = InOut.Positions.Num();

    // Triangles carried over from the previous mesh. The flat pass below must only split what
    // this call appends, otherwise an edited chunk would split the same geometry again every time.
    int32 KeptTriangleCount = 0;

    // ============ 1 & 2. 过滤与重排（全部裸指针，无函数调用） ============
    if (OldNumIndices == 0)
    {
        InOut.Reset();
    }
    else
    {
        TArray<uint32> KeptIndices;
        KeptIndices.SetNumUninitialized(OldNumIndices);

        TArray<bool> VertexUsed;
        VertexUsed.SetNumZeroed(OldNumVerts);

        const uint32* OldIndices = InOut.Indices.GetData();
        const FVector3f* OldPositions = InOut.Positions.GetData();
        uint32* KeptData = KeptIndices.GetData();
        int32 KeptCount = 0;

        const int32 CMinX = CellMin.X, CMaxX = CellMax.X;
        const int32 CMinY = CellMin.Y, CMaxY = CellMax.Y;
        const int32 CMinZ = CellMin.Z, CMaxZ = CellMax.Z;

        const int32 NumTris = OldNumIndices / 3;
        const uint32* I = OldIndices;
        for (int32 t = 0; t < NumTris; ++t)
        {
            const uint32 I0 = I[0], I1 = I[1], I2 = I[2];
            I += 3;

            const FVector3f& P0 = OldPositions[I0];
            const FVector3f& P1 = OldPositions[I1];
            const FVector3f& P2 = OldPositions[I2];

            // 手写极速 Min
            const float MinX = P0.X < P1.X ? (P0.X < P2.X ? P0.X : P2.X) : (P1.X < P2.X ? P1.X : P2.X);
            const float MinY = P0.Y < P1.Y ? (P0.Y < P2.Y ? P0.Y : P2.Y) : (P1.Y < P2.Y ? P1.Y : P2.Y);
            const float MinZ = P0.Z < P1.Z ? (P0.Z < P2.Z ? P0.Z : P2.Z) : (P1.Z < P2.Z ? P1.Z : P2.Z);

            // floorf 替代 FMath::FloorToInt
            const int32 CX = (int32)floorf((MinX - OffX) * InvVoxelSize + 1e-3f);
            const int32 CY = (int32)floorf((MinY - OffY) * InvVoxelSize + 1e-3f);
            const int32 CZ = (int32)floorf((MinZ - OffZ) * InvVoxelSize + 1e-3f);

            if (CX >= CMinX && CX <= CMaxX &&
                CY >= CMinY && CY <= CMaxY &&
                CZ >= CMinZ && CZ <= CMaxZ)
            {
                continue; // 丢弃
            }

            KeptData[KeptCount++] = I0;
            KeptData[KeptCount++] = I1;
            KeptData[KeptCount++] = I2;

            VertexUsed[I0] = true;
            VertexUsed[I1] = true;
            VertexUsed[I2] = true;
        }
        KeptIndices.SetNum(KeptCount, EAllowShrinking::No);
        KeptTriangleCount = KeptCount / 3;

        // 顶点重排
        TArray<int32> OldToNew;
        OldToNew.SetNumUninitialized(OldNumVerts);
        int32* OldToNewData = OldToNew.GetData();
        for (int32 i = 0; i < OldNumVerts; ++i) OldToNewData[i] = -1;

        TArray<FVector3f> NewPositions;
        TArray<FVector3f> NewNormals;
        TArray<FVector2f> NewUVs;
        TArray<FColor> NewColors;
        //TArray<float>     NewSurfaceHeights;

        NewPositions.SetNumUninitialized(OldNumVerts);
        NewNormals.SetNumUninitialized(OldNumVerts);
        NewUVs.SetNumUninitialized(OldNumVerts);
        NewColors.SetNumUninitialized(OldNumVerts);
        //NewSurfaceHeights.SetNumUninitialized(OldNumVerts);

        FVector3f* NewPosData = NewPositions.GetData();
        FVector3f* NewNormData = NewNormals.GetData();
        FVector2f* NewUVData = NewUVs.GetData();
        FColor* NewColorsData = NewColors.GetData();
        //float* NewHeightData = NewSurfaceHeights.GetData();

        const FVector3f* OldNormals = InOut.Normals.GetData();
        const FVector2f* OldUVs = InOut.UVs.GetData();
        //const float* OldHeights = InOut.SurfaceHeights.GetData();
        const FColor* OldColors = InOut.Colors.GetData();
        int32 NewVertCount = 0;
        for (int32 i = 0; i < OldNumVerts; ++i)
        {
            if (!VertexUsed[i]) continue;
            OldToNewData[i] = NewVertCount;
            NewPosData[NewVertCount] = OldPositions[i];
            NewNormData[NewVertCount] = OldNormals[i];
            NewUVData[NewVertCount] = OldUVs[i];
            //NewHeightData[NewVertCount] = OldHeights[i];
            NewColorsData[NewVertCount] = OldColors[i];
            ++NewVertCount;
        }

        NewPositions.SetNum(NewVertCount, EAllowShrinking::No);
        NewNormals.SetNum(NewVertCount, EAllowShrinking::No);
        NewUVs.SetNum(NewVertCount, EAllowShrinking::No);
        //NewSurfaceHeights.SetNum(NewVertCount, EAllowShrinking::No);
        NewColors.SetNum(NewVertCount, EAllowShrinking::No);
        for (int32 i = 0; i < KeptCount; ++i)
        {
            KeptData[i] = (uint32)OldToNewData[KeptData[i]];
        }

        InOut.Reset();
        InOut.Positions = MoveTemp(NewPositions);
        InOut.Normals = MoveTemp(NewNormals);
        InOut.UVs = MoveTemp(NewUVs);
        // InOut.SurfaceHeights = MoveTemp(NewSurfaceHeights);
        InOut.Indices = MoveTemp(KeptIndices);
        InOut.Colors = MoveTemp(NewColors);
    }

    // ============ 3. 局部 EdgeCache ============
    const int32 LocalN = FMath::Max(ACellX, FMath::Max(ACellY, ACellZ)) + 1;
    const int32 LocalEdgeCount = LocalN * LocalN * LocalN * 3;

    static thread_local TArray<int32> LocalEdgeCache;
    if (LocalEdgeCache.Num() < LocalEdgeCount)
        LocalEdgeCache.SetNumUninitialized(LocalEdgeCount);
    FMemory::Memset(LocalEdgeCache.GetData(), 0xFF, LocalEdgeCount * sizeof(int32));
    int32* EdgeCacheData = LocalEdgeCache.GetData();

    // ============ 4. 暴力预分配（不考虑空间，直接按每 Cell 最大理论值预分配） ============
    const int32 EstCells = ACellX * ACellY * ACellZ;
    const int32 EstVerts = EstCells * 12;
    const int32 EstIndices = EstCells * 15 * 3;

    const int32 OldVerts = InOut.Positions.Num();
    const int32 OldIndicesCount = InOut.Indices.Num();

    InOut.Positions.SetNumUninitialized(OldVerts + EstVerts, EAllowShrinking::No);
    InOut.Normals.SetNumUninitialized(OldVerts + EstVerts, EAllowShrinking::No);
    InOut.UVs.SetNumUninitialized(OldVerts + EstVerts, EAllowShrinking::No);
    InOut.Colors.SetNumUninitialized(OldVerts + EstVerts, EAllowShrinking::No);
    //InOut.SurfaceHeights.SetNumUninitialized(OldVerts + EstVerts, EAllowShrinking::No);
    InOut.Indices.SetNumUninitialized(OldIndicesCount + EstIndices, EAllowShrinking::No);
    FVector3f* PosData = InOut.Positions.GetData();
    FVector3f* NormData = InOut.Normals.GetData();
    FVector2f* UVData = InOut.UVs.GetData();
    //float* HeightData = InOut.SurfaceHeights.GetData();
    uint32* IndicesData = InOut.Indices.GetData();

    FColor* ColorsData = InOut.Colors.GetData();



    int32 CurVertCount = OldVerts;
    int32 CurIndexCount = OldIndicesCount;
    const FVoxel* VoxelsBase = Chunk.Voxels.GetData();
    const float* SurfaceGridData = Chunk.SurfaceGrid.GetData();

    // 静态数组替代 FIntVector 构造
    static const int32 CornerX[8] = { 0,1,0,1,0,1,0,1 };
    static const int32 CornerY[8] = { 0,0,1,1,0,0,1,1 };
    static const int32 CornerZ[8] = { 0,0,0,0,1,1,1,1 };
    constexpr int32 PaddedOffset = VoxelConfig::PaddedOffset;
    const float InvUV = 1.0f / 400.0f;

    // ============ 5. 核心生成（全部裸指针与标量运算） ============
    for (int32 x = CellMin.X; x <= CellMax.X; ++x)
    {
        const int32 XOffset = (x + 1) * PaddedNN;
        for (int32 y = CellMin.Y; y <= CellMax.Y; ++y)
        {
            const int32 YOffset = (y + 1) * PaddedN;
            for (int32 z = CellMin.Z; z <= CellMax.Z; ++z)
            {
                const int32 BaseIdx = XOffset + YOffset + z + 1;

                const int8 W0 = VoxelsBase[BaseIdx].Weight;
                const int8 W1 = VoxelsBase[BaseIdx + PaddedNN].Weight;
                const int8 W2 = VoxelsBase[BaseIdx + PaddedN].Weight;
                const int8 W3 = VoxelsBase[BaseIdx + PaddedNN + PaddedN].Weight;
                const int8 W4 = VoxelsBase[BaseIdx + 1].Weight;
                const int8 W5 = VoxelsBase[BaseIdx + PaddedNN + 1].Weight;
                const int8 W6 = VoxelsBase[BaseIdx + PaddedN + 1].Weight;
                const int8 W7 = VoxelsBase[BaseIdx + PaddedNN + PaddedN + 1].Weight;

                const uint32 Case =
                    ((W0 < 0) ? 0x01u : 0u) | ((W1 < 0) ? 0x02u : 0u) |
                    ((W2 < 0) ? 0x04u : 0u) | ((W3 < 0) ? 0x08u : 0u) |
                    ((W4 < 0) ? 0x10u : 0u) | ((W5 < 0) ? 0x20u : 0u) |
                    ((W6 < 0) ? 0x40u : 0u) | ((W7 < 0) ? 0x80u : 0u);
                if (Case == 0 || Case == 255) continue;

                int8 W[8] = { W0, W1, W2, W3, W4, W5, W6, W7 };

                const uint8 Class = regularCellClass[Case];
                const RegularCellData& CD = regularCellData[Class];
                const unsigned short* VD = regularVertexData[Case];

                int32 VertexIndices[12];
                int32 VCount = 0;

                for (int v = 0; v < 12; ++v)
                {
                    const unsigned short Entry = VD[v];
                    if (Entry == 0) break;

                    const int32 A = (Entry >> 4) & 0x0F;
                    const int32 B = Entry & 0x0F;
                    if (A >= 8 || B >= 8) continue;

                    const int32 AX = CornerX[A], AY = CornerY[A], AZ = CornerZ[A];
                    const int32 BX = CornerX[B], BY = CornerY[B], BZ = CornerZ[B];

                    const int32 StartX = x + (AX < BX ? AX : BX);
                    const int32 StartY = y + (AY < BY ? AY : BY);
                    const int32 StartZ = z + (AZ < BZ ? AZ : BZ);

                    int32 Dir;
                    if (AX != BX)      Dir = 0;
                    else if (AY != BY) Dir = 1;
                    else               Dir = 2;

                    const int32 LX = StartX - CellMin.X;
                    const int32 LY = StartY - CellMin.Y;
                    const int32 LZ = StartZ - CellMin.Z;
                    const int32 EdgeIdxPos = ((LX * LocalN + LY) * LocalN + LZ) * 3 + Dir;
                    int32& Cached = EdgeCacheData[EdgeIdxPos];

                    int32 GlobalIdx;
                    if (Cached >= 0)
                    {
                        GlobalIdx = Cached;
                    }
                    else
                    {
                        const int32 WA = (int32)W[A];
                        const int32 WB = (int32)W[B];

                        const int32 LA[3] = { x + AX, y + AY, z + AZ };
                        const int32 LB[3] = { x + BX, y + BY, z + BZ };
                        const double LA0[3] = { (double)LA[0], (double)LA[1], (double)LA[2] };
                        const double LB0[3] = { (double)LB[0], (double)LB[1], (double)LB[2] };

                        // Same helper and the same shared LOD0 lattice as GenerateRegular: an edited
                        // chunk and its untouched neighbour must put the crossing on their common border
                        // at the same point, so the chunk origin goes in before the interpolation and
                        // the value is rounded to float once, at its final magnitude, instead of a
                        // rounded product plus a rounded float offset.
                        double GA[3], GB[3];
                        VoxelLOD::L0Global(LA, ChunkOriginL0, GA);
                        VoxelLOD::L0Global(LB, ChunkOriginL0, GB);

                        const FVector3f AbsP = VoxelLOD::LatticeCrossPoint(GA, GB, WA, WB, (double)VoxelSize);

                        // Gradient / ground lookup stays in the chunk's own lattice.
                        const FVector3f Lattice = VoxelLOD::LatticeCrossPoint(LA0, LB0, WA, WB);
                        const int32 xi = FMath::RoundToInt(Lattice.X);
                        const int32 yi = FMath::RoundToInt(Lattice.Y);
                        const int32 zi = FMath::RoundToInt(Lattice.Z);

                        const float WPX = AbsP.X;
                        const float WPY = AbsP.Y;
                        const float WPZ = AbsP.Z;

                        // 仅传统模式需要：对量化后的密度网格做中心差分。默认的面法线 Pass 不读密度场，
                        // 每个交叉点因此省掉 6 次随机内存读。
                        float NX = 0.0f, NY = 0.0f, NZ = 1.0f;
                        if (NormalSource == EVoxelNormalSource::DensityGradient)
                        {
                            const int32 CenterIdx = (xi + 1) * PaddedNN + (yi + 1) * PaddedN + (zi + 1);

                            const float dx = (float)VoxelsBase[CenterIdx + PaddedNN].Weight - (float)VoxelsBase[CenterIdx - PaddedNN].Weight;
                            const float dy = (float)VoxelsBase[CenterIdx + PaddedN].Weight - (float)VoxelsBase[CenterIdx - PaddedN].Weight;
                            const float dz = (float)VoxelsBase[CenterIdx + 1].Weight - (float)VoxelsBase[CenterIdx - 1].Weight;

                            const float LenSq = dx * dx + dy * dy + dz * dz;
                            if (LenSq >= 1e-6f)
                            {
                                const float InvLen = 1.0f / sqrtf(LenSq);
                                NX = dx * InvLen;
                                NY = dy * InvLen;
                                NZ = dz * InvLen;
                            }
                        }

                        const int32 pix = xi + PaddedOffset;
                        const int32 piy = yi + PaddedOffset;
                        const float GroundZ = SurfaceGridData[pix * PaddedN + piy];
                        
                        GlobalIdx = CurVertCount++;

                        // 直接标量赋值，绝不构造临时结构体
                        PosData[GlobalIdx].X = WPX; PosData[GlobalIdx].Y = WPY; PosData[GlobalIdx].Z = WPZ;
                        NormData[GlobalIdx].X = NX; NormData[GlobalIdx].Y = NY; NormData[GlobalIdx].Z = NZ;
                        UVData[GlobalIdx].X = WPX * InvUV; UVData[GlobalIdx].Y = WPY * InvUV;
                        //HeightData[GlobalIdx] = GroundZ ;
                        ColorsData[GlobalIdx] = ComputeColor(PosData[GlobalIdx], NormData[GlobalIdx], GroundZ); // FColor(255, 0, 0);
                        
                        Cached = GlobalIdx;
                    }

                    VertexIndices[VCount++] = GlobalIdx;
                }

                const int32 TCount = CD.GetTriangleCount();
                for (int32 t = 0; t < TCount; ++t)
                {
                    const int32 I0 = CD.vertexIndex[t * 3 + 0];
                    const int32 I1 = CD.vertexIndex[t * 3 + 1];
                    const int32 I2 = CD.vertexIndex[t * 3 + 2];
                    if (I0 >= VCount || I1 >= VCount || I2 >= VCount) continue;

                    IndicesData[CurIndexCount++] = (uint32)VertexIndices[I0];
                    IndicesData[CurIndexCount++] = (uint32)VertexIndices[I2];
                    IndicesData[CurIndexCount++] = (uint32)VertexIndices[I1];
                }
            }
        }
    }

    // ============ 6. 修剪多余空间 ============
    InOut.Positions.SetNum(CurVertCount, EAllowShrinking::No);
    InOut.Normals.SetNum(CurVertCount, EAllowShrinking::No);
    InOut.UVs.SetNum(CurVertCount, EAllowShrinking::No);
    InOut.Colors.SetNum(CurVertCount, EAllowShrinking::No);

    //InOut.SurfaceHeights.SetNum(CurVertCount, EAllowShrinking::No);
    InOut.Indices.SetNum(CurIndexCount, EAllowShrinking::No);

    // Shading pass. Whole mesh here, including the triangles the filter above kept: it just
    // deleted geometry, so the normals the surviving vertices carry describe triangles that are
    // gone even where the surface itself did not move.
    const double BenchT1 = FPlatformTime::Seconds();
    const int32 BenchNewTris = InOut.Indices.Num() / 3 - KeptTriangleCount;
    const int32 BenchVerts = InOut.Positions.Num();

    if (NormalSource == EVoxelNormalSource::FlatFaceNormal)
    {
        ApplyFlatFaceNormals(InOut, KeptTriangleCount * 3);
    }
    else if (NormalSource == EVoxelNormalSource::FaceNormal)
    {
        ApplyFaceNormals(InOut, 0, 0);
    }
    else if (NormalSource == EVoxelNormalSource::FaceNormalWelded)
    {
        // Whole mesh, welded. This is the editing path, and InOut still holds the transition slab
        // from the previous build, so the regular cells regenerated above and the slab that survived
        // are welded in the same pass. Anything else lets an edited chunk grow back the hard band
        // edge the streaming path just removed.
        ApplyFaceNormalsWelded(InOut, 0, 0);
    }

    const double BenchT2 = FPlatformTime::Seconds();
    ++GPartialTimings.Calls;
    GPartialTimings.SweepMs += (BenchT1 - BenchT0) * 1000.0;
    GPartialTimings.ShadingMs += (BenchT2 - BenchT1) * 1000.0;
    GPartialTimings.CellsSwept += (int64)ACellX * ACellY * ACellZ;
    GPartialTimings.KeptTris += KeptTriangleCount;
    GPartialTimings.NewTris += BenchNewTris;
    GPartialTimings.Verts += BenchVerts;
}

FTransvoxelMesher::FPartialTimings FTransvoxelMesher::GetPartialTimings()
{
    return GPartialTimings;
}

void FTransvoxelMesher::ResetPartialTimings()
{
    GPartialTimings = FPartialTimings();
}
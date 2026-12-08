// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "TransvoxelMesher.h"
#include "Transvoxel.h"
#include "TransvoxelColor.h"

// =====================================================================================
// Transition cells (Transvoxel Algorithm, sections 4.2 - 4.5).
//
// A chunk of LOD L holds ChunkSize cells of edge (VoxelSize << L). On every face flagged in
// its transition mask - meaning all four LOD-(L-1) chunks across that face are loaded - the
// chunk adds a slab of transition cells that is one *fine* cell thick: ChunkSize x ChunkSize
// cells, each covering one coarse cell footprint, whose depth is one fine voxel (half a coarse
// cell). The slab has two faces:
//
//   * its full-resolution face lies on the plane shared with the finer region and samples the
//     LOD-(L-1) lattice, so it meets that region's regular cells exactly;
//   * its half-resolution face lies on this chunk's coarse lattice, so it meets this chunk's
//     own regular cells exactly.
//
// One transition cell has 13 table corners but only 9 independent samples:
//
//        6 --- 7 --- 8          corners 0..8 : the nine fine samples on the shared plane,
//        |     |     |                          numbered Row * 3 + Col, U along
//        2 --- 3 --- 4                          TangentAxes(Face).UAxis, V along VAxis
//        |     |     |
//        0 --- 1 --- 2          corners 9..12 : the four coarse lattice corners under the
//                                                  plane corners 0, 2, 6, 8
//
// The half-resolution corners copy the plane corner directly above them (TransitionCoarseSource),
// which is why transitionCellClass / transitionVertexData are indexed by nine bits - "we
// consider only nine samples of the high-resolution data" (section 4.3). Verified against the
// shipped tables with Tools/derive_bits.py: the 16 edge pairs of transitionVertexData split
// into 12 plane pairs (corners 0..8) and 4 half-resolution pairs (corners 9..12), with no
// pair mixing the two, which is why the two caches below are separate.
//
// The half-resolution corners use VoxelLOD::LatticeLocalL0, the same primary/secondary rule the
// regular mesher applies to the same coarse lattice point. Without it the slab and the coarse
// regular cells would cut their shared edges at different parameters and tear the seam.
//
// Tools/tv_lod3.py meshes whole multi-LOD terrains with this exact scheme (13 corner model,
// 9-bit case, per-vertex scaling) and proves every internal edge is used exactly twice with
// opposite winding; Tools/tv_lod_corner.py adds the case where three transitioned faces of one
// chunk meet. Winding here is the mirror of that proof: the regular mesher emits
// (I0, I2, I1) unconditionally, and a transition class emits (I0, I2, I1) when the table's
// high bit is set and (I0, I1, I2) when it is not (see TRANS_FLIP_BASE in tv_lod3.py, which
// was validated as False).
// =====================================================================================

namespace
{
	using FTransitionFineFace = VoxelLOD::FTransitionFineFace;

	// Grid corner (Row * 3 + Col) -> bit inside the 9-bit transition case index.
	// Derived from the tables themselves by Tools/derive_bits.py.
	const int32 TransitionGridBit[9] = { 0, 1, 2, 7, 8, 3, 6, 5, 4 };

	// Table corner 9, 10, 11, 12 -> the plane corner directly above it.
	const int32 TransitionCoarseSource[4] = { 0, 2, 6, 8 };
}

void FTransvoxelMesher::GenerateTransitionFace(
	const FVoxelChunkData& Chunk,
	const VoxelLOD::FTransitionFaceData& FineFaces,
	int32 Face,
	uint8 TransitionMask,
	float VoxelSize,
	int32 LOD,
	const FIntVector& ChunkOriginL0,
	FVoxelMeshData& Out)
{
	if (Face < 0 || Face >= VoxelLOD::FaceCount || LOD <= 0)
	{
		return;
	}

	const FTransitionFineFace* Grid = FineFaces.Get(Face);
	if (!Grid)
	{
		// No high-resolution data for this face: meshing it would open a crack.
		return;
	}

	const int32 N = VoxelConfig::ChunkSize;             // 64 transition cells per face edge
	const int32 M = FTransitionFineFace::SamplesPerRow; // 129 fine samples per face row
	const int32 PaddedN = VoxelConfig::PaddedStride;    // 67
	const int32 PaddedNN = PaddedN * PaddedN;
	const int32 Off = VoxelConfig::PaddedOffset;
	const int32 S = VoxelLOD::Step(LOD);                // coarse voxel, in LOD0 voxels
	const int32 FS = S >> 1;                            // fine voxel (= slab depth), in LOD0 voxels

	int32 Axis, Sign;
	VoxelLOD::AxisAndSign(Face, Axis, Sign);
	int32 UAxis, VAxis;
	VoxelLOD::TangentAxes(Face, UAxis, VAxis);

	// Coarse lattice index of the shared plane, and its chunk-local LOD0 coordinate.
	const int32 FaceLat = (Sign > 0) ? N : 0;
	const int32 PlaneL0 = (Sign > 0) ? (N * S) : 0;

	const FVoxel* VoxelsBase = Chunk.Voxels.GetData();
	const float* SurfaceGridData = Chunk.SurfaceGrid.GetData();

	// This chunk's own coarse lattice sample; used for shading gradients only.
	auto CoarseWeightAt = [&](int32 i, int32 j, int32 k) -> float
	{
		const int32 ix = FMath::Clamp(i, -Off, N + Off) + Off;
		const int32 iy = FMath::Clamp(j, -Off, N + Off) + Off;
		const int32 iz = FMath::Clamp(k, -Off, N + Off) + Off;
		return (float)VoxelsBase[ix * PaddedNN + iy * PaddedN + iz].Weight;
	};

	// Two vertex caches: a plane edge and a half-resolution edge are never the same edge,
	// and each is shared by the neighbouring transition cells of this face only.
	static thread_local TArray<int32> CachePlane;
	static thread_local TArray<int32> CacheHalf;
	const int32 PlaneCount = M * M * 2;
	const int32 HalfCount = (N + 1) * (N + 1) * 2;
	if (CachePlane.Num() < PlaneCount) CachePlane.SetNumUninitialized(PlaneCount);
	if (CacheHalf.Num() < HalfCount) CacheHalf.SetNumUninitialized(HalfCount);
	FMemory::Memset(CachePlane.GetData(), 0xFF, PlaneCount * sizeof(int32));
	FMemory::Memset(CacheHalf.GetData(), 0xFF, HalfCount * sizeof(int32));
	int32* PlaneData = CachePlane.GetData();
	int32* HalfData = CacheHalf.GetData();

	Out.Positions.Reserve(Out.Positions.Num() + 2048);
	Out.Normals.Reserve(Out.Normals.Num() + 2048);
	Out.UVs.Reserve(Out.UVs.Num() + 2048);
	Out.Colors.Reserve(Out.Colors.Num() + 2048);
	Out.Indices.Reserve(Out.Indices.Num() + 2048);

	const FVector3f FaceFallbackNormal(
		(Axis == 0) ? (float)Sign : 0.f,
		(Axis == 1) ? (float)Sign : 0.f,
		(Axis == 2) ? (float)Sign : 0.f);

	// Shading normals are taken from this slab's own triangles at the bottom of this function.
	// Everything the slab appends is new: the regular pass already filled the vertex pool up to
	// FirstVertexForNormals, and no transition triangle reaches back into it.
	const EVoxelNormalSource NormalSource = GetNormalSource();
	const int32 FirstIndexForNormals = Out.Indices.Num();
	const int32 FirstVertexForNormals = Out.Positions.Num();

	int32 FineIdx[9][2];
	int32 CoarseIdx[4][2];
	float W[13];

	for (int32 cu = 0; cu < N; ++cu)
	{
		for (int32 cv = 0; cv < N; ++cv)
		{
			// ---------------- 1. the nine full-resolution samples ----------------
			for (int32 k = 0; k < 9; ++k)
			{
				const int32 gu = 2 * cu + (k % 3);
				const int32 gv = 2 * cv + (k / 3);
				FineIdx[k][0] = gu;
				FineIdx[k][1] = gv;
				W[k] = (float)Grid->Get(gu, gv);
			}

			// ---------------- 2. the four half-resolution corners copy them ----------------
			for (int32 m = 0; m < 4; ++m)
			{
				const int32 Src = TransitionCoarseSource[m];
				CoarseIdx[m][0] = cu + ((Src % 3) == 2 ? 1 : 0);
				CoarseIdx[m][1] = cv + ((Src / 3) == 2 ? 1 : 0);
				W[9 + m] = W[Src];
			}

			// ---------------- 3. 9-bit case index ----------------
			uint32 Case = 0;
			for (int32 k = 0; k < 9; ++k)
			{
				if (W[k] < 0.f)
				{
					Case |= (1u << TransitionGridBit[k]);
				}
			}
			if (Case == 0u || Case == 511u)
			{
				continue;   // the isosurface misses this cell
			}

			const uint8 ClassAndFlip = transitionCellClass[Case];
			const uint8 Class = ClassAndFlip & 0x7F;
			const bool bFlipWinding = (ClassAndFlip & 0x80) != 0;

			const TransitionCellData& CD = transitionCellData[Class];
			const unsigned short* VD = transitionVertexData[Case];

			// ---------------- 4. vertices on the crossed edges ----------------
			int32 VertexIndices[12];
			int32 VCount = 0;

			for (int32 v = 0; v < 12; ++v)
			{
				const unsigned short Entry = VD[v];
				if (Entry == 0)
				{
					break;
				}

				const int32 A = (Entry >> 4) & 0x0F;
				const int32 B = Entry & 0x0F;
				if (A > 12 || B > 12 || (A < 9) != (B < 9))
				{
					continue;   // tables contain no plane / half-resolution mixed edge
				}

				const bool bPlane = (A < 9);
				const int32 Au = (bPlane ? FineIdx[A][0] : CoarseIdx[A - 9][0]);
				const int32 Av = (bPlane ? FineIdx[A][1] : CoarseIdx[A - 9][1]);
				const int32 Bu = (bPlane ? FineIdx[B][0] : CoarseIdx[B - 9][0]);
				const int32 Bv = (bPlane ? FineIdx[B][1] : CoarseIdx[B - 9][1]);

				int32 Dir;
				if (Au != Bu)       Dir = 0;   // along UAxis
				else if (Av != Bv)  Dir = 1;   // along VAxis
				else                continue;  // no such edge in these tables

				const int32 StartU = FMath::Min(Au, Bu);
				const int32 StartV = FMath::Min(Av, Bv);

				int32& Cached = bPlane
					? PlaneData[((StartU * M) + StartV) * 2 + Dir]
					: HalfData[((StartU * (N + 1)) + StartV) * 2 + Dir];

				int32 GlobalIdx;
				if (Cached >= 0)
				{
					GlobalIdx = Cached;
				}
				else
				{
					const int32 WA = (int32)W[A];
					const int32 WB = (int32)W[B];

					// Endpoints in chunk-local LOD0 voxels.
					int32 LA[3], LB[3];

					if (bPlane)
					{
						// The shared plane is never moved: its lattice is the fine one.
						for (int32 a = 0; a < 3; ++a) { LA[a] = 0; LB[a] = 0; }
						LA[Axis] = PlaneL0;  LB[Axis] = PlaneL0;
						LA[UAxis] = Au * FS; LA[VAxis] = Av * FS;
						LB[UAxis] = Bu * FS; LB[VAxis] = Bv * FS;
					}
					else
					{
						// Half-resolution face: exactly the rule the regular mesher uses for
						// this coarse lattice point, so the two agree vertex for vertex.
						int32 CoarseA[3], CoarseB[3];
						CoarseA[Axis] = FaceLat; CoarseA[UAxis] = Au; CoarseA[VAxis] = Av;
						CoarseB[Axis] = FaceLat; CoarseB[UAxis] = Bu; CoarseB[VAxis] = Bv;
						VoxelLOD::LatticeLocalL0(CoarseA[0], CoarseA[1], CoarseA[2], TransitionMask, LOD, LA);
						VoxelLOD::LatticeLocalL0(CoarseB[0], CoarseB[1], CoarseB[2], TransitionMask, LOD, LB);
					}

					// Lifted into the same shared LOD0 lattice the regular cells of this chunk use, so the
					// slab and the fine chunk on the far side of the plane interpolate the very same two
					// integers and round the same double to the same float.
					double GA[3], GB[3];
					VoxelLOD::L0Global(LA, ChunkOriginL0, GA);
					VoxelLOD::L0Global(LB, ChunkOriginL0, GB);

					// Same helper and the same direction-independent form as GenerateRegular: the slab and
					// the fine chunk on the far side of the plane name these two endpoints the other way
					// round, and have to land on the same float.
					const FVector3f AbsP = VoxelLOD::LatticeCrossPoint(GA, GB, WA, WB, (double)VoxelSize);

					// Shading gradient and ground height in this chunk's coarse lattice space.
					int32 Grad[3];
					Grad[Axis] = FaceLat;
					Grad[UAxis] = bPlane ? FMath::RoundToInt((float)Au * 0.5f) : Au;
					Grad[VAxis] = bPlane ? FMath::RoundToInt((float)Av * 0.5f) : Av;

					// The lattice point also picks the ground height for the colour ramp, so it is
					// computed either way; the six scattered density reads are legacy-only.
					FVector3f Normal = FaceFallbackNormal;
					if (NormalSource == EVoxelNormalSource::DensityGradient)
					{
						Normal = FVector3f(
							CoarseWeightAt(Grad[0] + 1, Grad[1], Grad[2]) - CoarseWeightAt(Grad[0] - 1, Grad[1], Grad[2]),
							CoarseWeightAt(Grad[0], Grad[1] + 1, Grad[2]) - CoarseWeightAt(Grad[0], Grad[1] - 1, Grad[2]),
							CoarseWeightAt(Grad[0], Grad[1], Grad[2] + 1) - CoarseWeightAt(Grad[0], Grad[1], Grad[2] - 1));

						if (Normal.SizeSquared() < 1e-6f)
						{
							// The one normal a transition cell always has: the coarse face it sits on.
							Normal = FaceFallbackNormal;
						}
						else
						{
							Normal = Normal.GetSafeNormal();
						}
					}

					const int32 pix = FMath::Clamp(Grad[0] + Off, 0, PaddedN - 1);
					const int32 piy = FMath::Clamp(Grad[1] + Off, 0, PaddedN - 1);
					const float GroundZ = SurfaceGridData[pix * PaddedN + piy];

					GlobalIdx = Out.Positions.Num();
					Out.Positions.Add(AbsP);
					Out.Normals.Add(Normal);
					Out.UVs.Add(FVector2f::ZeroVector);
					Out.Colors.Add(ComputeVoxelVertexColor(AbsP, Normal, GroundZ));

					Cached = GlobalIdx;
				}

				VertexIndices[VCount] = GlobalIdx;
				++VCount;
			}

			// ---------------- 5. triangles ----------------
			const int32 TCount = CD.GetTriangleCount();
			for (int32 t = 0; t < TCount; ++t)
			{
				const int32 I0 = CD.vertexIndex[t * 3 + 0];
				const int32 I1 = CD.vertexIndex[t * 3 + 1];
				const int32 I2 = CD.vertexIndex[t * 3 + 2];
				if (I0 >= VCount || I1 >= VCount || I2 >= VCount)
				{
					continue;
				}

				const int32 V0 = VertexIndices[I0];
				const int32 V1 = VertexIndices[I1];
				const int32 V2 = VertexIndices[I2];

				// Mirror of Tools/tv_lod3.py::dedupe: drop only a triangle whose vertices
				// coincide.  A transition cell can legitimately produce three *collinear*
				// crossings on the shared plane; that sliver is exactly what closes the seam
				// against the fine side (which subdivides A-C through D), so an area test
				// here would open three boundary edges at the LOD interface.
				if (V0 == V1 || V1 == V2 || V0 == V2)
				{
					continue;   // collapsed layer: duplicated vertex
				}

				const FVector3f& P0 = Out.Positions[V0];
				const FVector3f& P1 = Out.Positions[V1];
				const FVector3f& P2 = Out.Positions[V2];
				if (P0 == P1 || P1 == P2 || P0 == P2)
				{
					continue;   // collapsed layer: duplicated position
				}

				// Mirror of Tools/tv_lod3.py with TRANS_FLIP_BASE = False: the table flip bit
				// selects the reversed order, the plain class keeps the table order.
				if (bFlipWinding)
				{
					Out.Indices.Add((uint32)V0);
					Out.Indices.Add((uint32)V2);
					Out.Indices.Add((uint32)V1);
				}
				else
				{
					Out.Indices.Add((uint32)V0);
					Out.Indices.Add((uint32)V1);
					Out.Indices.Add((uint32)V2);
				}
			}
		}
	}

	// Shading pass, slab only: the regular cells this chunk already wrote keep their own normals.
	//
	// FaceNormalWelded is skipped here, and skipping it is the point of that mode: the regular
	// boundary vertex and the slab vertex sitting on the same position are only welded by a pass that
	// runs once, after the slab is appended. Per face, each side averages its own triangles and the
	// two disagree at the position they are required to share - VoxelTerrain.SeamCheck counts those
	// disagreements, and it is the hard edge this mode exists to remove.
	if (NormalSource == EVoxelNormalSource::FlatFaceNormal)
	{
		ApplyFlatFaceNormals(Out, FirstIndexForNormals);
	}
	else if (NormalSource == EVoxelNormalSource::FaceNormal)
	{
		ApplyFaceNormals(Out, FirstIndexForNormals, FirstVertexForNormals);
	}
}

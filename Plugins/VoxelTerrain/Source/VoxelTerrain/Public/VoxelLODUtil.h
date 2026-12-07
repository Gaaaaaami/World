// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "VoxelTypes.h"
#include "VoxelChunkData.h"

/**
 * Multi-LOD Transvoxel policy: chunk addressing, LOD windows, the transition mask,
 * the high-resolution face samples and the primary/secondary lattice positions.
 *
 * Everything here is the C++ mirror of Tools/tv_lod3.py, which meshes whole multi-LOD
 * terrains with exact rational arithmetic and proves the result is watertight
 * (every internal triangle edge used exactly twice, with opposite winding).
 * If you change a rule here, change it there and re-run Tools/tv_lod3.py.
 *
 * CONVENTIONS
 *   - Every lattice coordinate below is expressed in LOD0 voxels ("L0 units").
 *   - A LOD L chunk has voxels of edge Step = 2^L L0 voxels and covers the 2^L cube of
 *     LOD0 chunks [Key << L, (Key << L) + 2^L) on each axis, so
 *     WorldOrigin = Key * (ChunkSize * VoxelSize << L).
 *   - A chunk always holds ChunkSize cells of its own LOD (64), so a LOD L chunk and its
 *     4 LOD-(L-1) neighbours share a face that carries 2 * ChunkSize + 1 = 129 samples of
 *     the finer lattice along each tangent axis.
 *   - LOD windows are aligned to 2 in each LOD's own chunk units. That is what makes the
 *     decision "this coarse chunk is replaced by finer chunks" atomic: a window boundary
 *     never cuts a coarse chunk in half. Alignment alone is not enough: alignment may only
 *     move one bound, and a window that ends at the same plane as the window below it leaves no
 *     room for a resident chunk of that level at the interface. See rule 8.
 *
 * WATERTIGHT RULES (all validated by Tools/tv_lod3.py, Tools/tv_lod_suite.py,
 * Tools/tv_lod_suite2.py and Tools/tv_lod_corner.py):
 *   1. A LOD L chunk is dropped only when fully covered by the LOD-(L-1) window.
 *   2. A coarse face carries a transition layer only when all 4 LOD-(L-1) chunks across
 *      that face are loaded -> FChunkKey mask bit per face.
 *   3. The coarse regular mesher KEEPS its outermost cell layer; it does not skip it.
 *      Cells are scaled, not dropped.
 *   4. Scaling is per lattice POINT, never per chunk or per axis: a boundary lattice point
 *      is moved to the half-resolution plane only when every chunk face touching that point
 *      is transitioned. If any face touching it is shared with a same-LOD neighbour, the
 *      point keeps its primary (unscaled) position so both chunks agree exactly.
 *   5. Values on a transitioned plane come from the fine (LOD-(L-1)) samples. The coarse
 *      regular mesher uses those same values for its boundary lattice points, so the
 *      regular cells, the transition layer and the fine chunk on the far side all cut a
 *      shared edge with identical weights and therefore identical vertices.
 *   6. A transition cell has 13 table corners but only 9 independent samples: the four
 *      half-resolution corners copy the full-resolution corner directly above them.
 *   7. Zero-area triangles (collapsed transition layers) are dropped.
 *   8. Every coarser window keeps at least one whole chunk of its own between itself and the
 *      footprint of the window of the level below, on all six sides (VoxelLOD::EnsureNestingMargin,
 *      UVoxelTerrainComponent::MinNestingMarginChunks). Coverage is decided by the FINER window, so
 *      an LOD-(L-1) chunk inside the LOD-(L-2) footprint is dropped however the LOD-(L-1) window is
 *      bounded; if the LOD-(L) window then ends at the same plane, the resident LOD-L chunk there has
 *      no LOD-(L-1) neighbour for rule 2 to find, while chunks two levels finer are directly across
 *      that face. The mesher then either meshes a plain coarse face against a plain fine face (open
 *      edges) or fails BuildFineFace and skips the whole face group (a hole). This rule is what
 *      `LODShellChunks >= 2` used to guarantee by accident; with it enforced, a shell of 1 is watertight
 *      too and the shell count is only a cost knob.
 */
namespace VoxelLOD
{
    /** Highest LOD the streaming system is allowed to request. */
    static constexpr int32 MaxLOD = 3;

    /** LOD window bounds are multiples of this, in that LOD's own chunk units. */
    static constexpr int32 WindowAlign = 2;

    /** Face directions: 0 = -X, 1 = +X, 2 = -Y, 3 = +Y, 4 = -Z, 5 = +Z. */
    enum EFace : int32 { NegX = 0, PosX = 1, NegY = 2, PosY = 3, NegZ = 4, PosZ = 5, FaceCount = 6 };

    // ============================ basic units ============================

    /** Fine (LOD0) voxels spanned by one voxel of this LOD. */
    FORCEINLINE int32 Step(int32 LOD) { return 1 << LOD; }

    /** LOD0 chunks covered by one chunk of this LOD (per axis). */
    FORCEINLINE int32 CoveredBaseChunks(int32 LOD) { return 1 << LOD; }

    /** Edge length in cm of one chunk at this LOD. */
    FORCEINLINE double ChunkWorldSize(int32 LOD)
    {
        return (double)VoxelConfig::ChunkSize * (double)VoxelConfig::VoxelSize * (double)(1 << LOD);
    }

    /** Voxel edge length in cm at this LOD. */
    FORCEINLINE double VoxelWorldSize(int32 LOD)
    {
        return (double)VoxelConfig::VoxelSize * (double)(1 << LOD);
    }

    FORCEINLINE FVector WorldOrigin(const FChunkKey& Key)
    {
        const double S = ChunkWorldSize(Key.LOD);
        return FVector((double)Key.X * S, (double)Key.Y * S, (double)Key.Z * S);
    }

    FORCEINLINE int32 AxisIndex(const FChunkKey& Key, int32 Axis)
    {
        return (Axis == 0) ? Key.X : (Axis == 1) ? Key.Y : Key.Z;
    }

    /** Half-open LOD0 chunk range [Begin, End) this chunk covers along one axis. */
    FORCEINLINE int32 AxisBegin(const FChunkKey& Key, int32 Axis)
    {
        return AxisIndex(Key, Axis) << Key.LOD;
    }
    FORCEINLINE int32 AxisEnd(const FChunkKey& Key, int32 Axis)
    {
        return AxisBegin(Key, Axis) + (1 << Key.LOD);
    }

    /** Same, in LOD0 voxel units (multiply a chunk index by ChunkSize). */
    FORCEINLINE int32 L0Origin(const FChunkKey& Key, int32 Axis)
    {
        return AxisBegin(Key, Axis) * VoxelConfig::ChunkSize;
    }
    FORCEINLINE int32 L0End(const FChunkKey& Key, int32 Axis)
    {
        return AxisEnd(Key, Axis) * VoxelConfig::ChunkSize;
    }

    FORCEINLINE void AxisAndSign(int32 Face, int32& Axis, int32& Sign)
    {
        Axis = Face >> 1;
        Sign = (Face & 1) ? 1 : -1;
    }

    /**
     * Tangent axes of a face, ordered so that (U, V, outward normal) is right handed on
     * every face. Both the mesher and the streaming code index face data with this order,
     * which is what keeps one single winding rule valid for all six faces.
     */
    FORCEINLINE void TangentAxes(int32 Face, int32& UAxis, int32& VAxis)
    {
        switch (Face)
        {
        case PosX: UAxis = 1; VAxis = 2; break;   // Y x Z = +X
        case NegX: UAxis = 2; VAxis = 1; break;   // Z x Y = -X
        case PosY: UAxis = 2; VAxis = 0; break;   // Z x X = +Y
        case NegY: UAxis = 0; VAxis = 2; break;   // X x Z = -Y
        case PosZ: UAxis = 0; VAxis = 1; break;   // X x Y = +Z
        default:   UAxis = 1; VAxis = 0; break;   // Y x X = -Z
        }
    }

    FORCEINLINE int32 FloorDiv(int32 Value, int32 Divisor)
    {
        const int32 Q = Value / Divisor;
        const int32 R = Value % Divisor;
        return (R != 0 && R < 0) ? Q - 1 : Q;
    }
    FORCEINLINE int32 CeilDiv(int32 Value, int32 Divisor)
    {
        return -FloorDiv(-Value, Divisor);
    }
    FORCEINLINE int32 AlignDown(int32 Value, int32 StepIn)
    {
        return FloorDiv(Value, StepIn) * StepIn;
    }
    FORCEINLINE int32 AlignUp(int32 Value, int32 StepIn)
    {
        return CeilDiv(Value, StepIn) * StepIn;
    }

    // ============================ neighbours ============================

    /**
     * The 4 LOD-(L-1) chunks on the far side of face Face, ordered Out[qu * 2 + qv] with
     * qu stepping along TangentAxes(Face).UAxis and qv along VAxis. This ordering is shared
     * by the face sample grid, so index 0 is always the same corner of the face.
     * Valid for LOD > 0 only.
     */
    FORCEINLINE void FineFaceChunks(const FChunkKey& Key, int32 Face, FChunkKey Out[4])
    {
        int32 Axis, Sign;
        AxisAndSign(Face, Axis, Sign);
        int32 UAxis, VAxis;
        TangentAxes(Face, UAxis, VAxis);

        const int32 AIdx = AxisIndex(Key, Axis);
        const int32 AOut = (Sign > 0) ? (AIdx * 2 + 2) : (AIdx * 2 - 1);
        const int32 UBase = AxisIndex(Key, UAxis) * 2;
        const int32 VBase = AxisIndex(Key, VAxis) * 2;

        for (int32 qu = 0; qu < 2; ++qu)
        {
            for (int32 qv = 0; qv < 2; ++qv)
            {
                int32 C[3];
                C[Axis] = AOut;
                C[UAxis] = UBase + qu;
                C[VAxis] = VBase + qv;
                Out[qu * 2 + qv] = FChunkKey(C[0], C[1], C[2], Key.LOD - 1);
            }
        }
    }

    /** Key of the LOD+1 chunk that shares face Face of this chunk (false when unaligned). */
    FORCEINLINE bool CoarseNeighbour(const FChunkKey& Key, int32 Face, FChunkKey& OutKey)
    {
        if (Key.LOD >= MaxLOD) return false;

        int32 Axis, Sign;
        AxisAndSign(Face, Axis, Sign);

        const int32 CoarseLOD = Key.LOD + 1;
        const int32 Begin = AxisBegin(Key, Axis);
        const int32 End = AxisEnd(Key, Axis);
        const int32 AdjacentBase = (Sign > 0) ? End : Begin - 1;
        const int32 CoarseIdx = FloorDiv(AdjacentBase, 1 << CoarseLOD);

        const int32 CoarseBegin = CoarseIdx << CoarseLOD;
        const bool bAligned = (Sign > 0) ? (CoarseBegin == End) : (CoarseBegin + (1 << CoarseLOD) == Begin);
        if (!bAligned) return false;

        int32 C[3] = { Key.X, Key.Y, Key.Z };
        C[Axis] = CoarseIdx;
        OutKey = FChunkKey(C[0], C[1], C[2], CoarseLOD);
        return true;
    }

    // ============================ LOD windows ============================

    /** Half-open chunk range [Lo, Hi) of one LOD, in that LOD's own chunk units. */
    struct FLODWindow
    {
        int32 Lo[3] = { 0, 0, 0 };
        int32 Hi[3] = { 0, 0, 0 };
        /** LOD these chunk indices belong to. */
        int32 LOD = 0;

        /** True when Key (at this window's LOD) lies inside the window. */
        bool Contains(const FChunkKey& Key) const
        {
            for (int32 a = 0; a < 3; ++a)
            {
                const int32 Idx = AxisIndex(Key, a);
                if (Idx < Lo[a] || Idx >= Hi[a]) return false;
            }
            return true;
        }

        /**
         * True when this (finer) window fully covers chunk Key (Key must be coarser).
         *
         * Both sides are converted to LOD0 chunk units: this window is indexed in LOD-`LOD`
         * chunks, so its bounds shift by LOD; Key is indexed in LOD-Key.LOD chunks, so it shifts
         * by Key.LOD. (Shifting by LOD - Key.LOD instead of by LOD made this always false.)
         */
        bool Covers(const FChunkKey& Key) const
        {
            if (LOD >= Key.LOD) return false;   // only a finer window can cover a coarser chunk

            for (int32 a = 0; a < 3; ++a)
            {
                const int32 Begin = AxisIndex(Key, a) << Key.LOD;
                const int32 End = Begin + (1 << Key.LOD);
                const int32 WLo = Lo[a] << LOD;
                const int32 WHi = Hi[a] << LOD;
                if (WLo > Begin || WHi < End) return false;
            }
            return true;
        }
    };

    /**
     * Build the window of every LOD from LOD0 upwards.
     *
     * @param L0Radius  Half-extent of the LOD0 load box, in LOD0 chunks (the same units as
     *                  UVoxelTerrainComponent::LOD0RadiusChunksXY / LOD0RadiusChunksZ),
     *                  relative to the camera's LOD0 chunk.
     * @param Shell     Extra thickness added at each LOD, in that LOD's own chunk units.
     * @param MaxLod    Highest LOD to build (clamped to VoxelLOD::MaxLOD).
     *
     * Each window is aligned to WindowAlign in its own units, which keeps the levels nested; the
     * "a coarse chunk is either fully covered or fully outside" property additionally needs
     * AlignWindowForCoverage, because a window only has that property once it is expressed in
     * absolute chunk indices (i.e. after the camera offset has been added).
     */
    inline void BuildLODWindows(const FIntVector& L0Radius, int32 Shell, int32 MaxLod,
        TArray<FLODWindow>& Out)
    {
        MaxLod = FMath::Clamp(MaxLod, 0, MaxLOD);
        Out.SetNum(MaxLod + 1);

        for (int32 a = 0; a < 3; ++a)
        {
            Out[0].Lo[a] = AlignDown(-L0Radius[a], WindowAlign);
            Out[0].Hi[a] = AlignUp(L0Radius[a] + 1, WindowAlign);
        }
        Out[0].LOD = 0;

        for (int32 L = 1; L <= MaxLod; ++L)
        {
            for (int32 a = 0; a < 3; ++a)
            {
                const int32 PrevLo = Out[L - 1].Lo[a];
                const int32 PrevHi = Out[L - 1].Hi[a];
                Out[L].Lo[a] = AlignDown(FloorDiv(PrevLo, 2) - Shell, WindowAlign);
                Out[L].Hi[a] = AlignUp(CeilDiv(PrevHi, 2) + Shell, WindowAlign);
            }
            Out[L].LOD = L;
        }
    }

    /** True when chunk Key is fully replaced by chunks of a finer LOD. */
    inline bool IsCoveredByFiner(const FChunkKey& Key, const TArray<FLODWindow>& Windows)
    {
        if (Key.LOD <= 0) return false;
        for (int32 L = Key.LOD - 1; L >= 0; --L)
        {
            if (L >= Windows.Num()) continue;
            if (Windows[L].Covers(Key)) return true;
        }
        return false;
    }

    /**
     * Alignment the bounds of a LOD-`LOD` window must have, in that window's own chunk units, so
     * that a coverage decision can never fall strictly inside a coarser chunk.
     *
     * A LOD-L chunk covers 2^(L-L') chunks of a finer LOD L'. If a finer window's bound lands in
     * the middle of that range, the coarse chunk is not covered (so `IsCoveredByFiner` keeps it and
     * it keeps meshing its own surface) while its finer children inside the window are meshed too,
     * and both meshes then cover the same volume. That is exactly what `VoxelTerrain.OverlapCheck`
     * counts as an overlap, and it is what a watertight check then reports as cracks.
     *
     * Two per level is enough, and it is what the nesting of the windows already asks for:
     * BuildLODWindows derives each window from the one below it by halving and adding `Shell`, so
     * every LOD-L' window sits inside the volume its coarser window covers, and a bound that is a
     * multiple of 2 cannot cut a coarser chunk's child group {2k, 2k+1}. Rounding the fine windows
     * to 2^(MaxLod-LOD) instead keeps the same property but pays for it in resident chunks - at
     * MaxLOD 3 a 4 x 4 x 1 radius becomes a 16 x 16 x 8 LOD0 window instead of 10 x 10 x 4, which is
     * the reason a fourth LOD level used to look far more expensive than it is. Mode 1 keeps that
     * older rule for A/B measurement (`VoxelTerrain.AlignPolicy 1`).
     */
    FORCEINLINE int32 CoverageAlignment(int32 LOD, int32 MaxLod, int32 AlignMode = 0)
    {
        if (AlignMode != 0) return FMath::Max(1, 1 << (MaxLod - LOD));
        return (LOD < MaxLod) ? WindowAlign : 1;
    }

    /**
     * Grow a window until its bounds are multiples of CoverageAlignment. Only ever enlarges the
     * window, so a chunk that was covered or requested before stays covered or requested.
     *
     * Both bounds move outward, which is not a detail: the windows are nested, and a level's shell
     * thickness over the level below it is exactly `Shell` chunks of that level (BuildLODWindows
     * halves the window below and adds `Shell`). Rounding only the low bound and re-deriving the
     * high bound from an aligned *size* throws that margin away on the other side - at shell 1 it
     * made the LOD0 window and the LOD1 window share their outer plane, so every LOD1 chunk at that
     * plane counted as covered-by-finer and was dropped, and the LOD2 chunk there had no LOD1
     * neighbour left to stitch against. It meshed a plain coarse face against a plain fine face two
     * levels down (cracks), or failed BuildFineFace and skipped the whole face group (a hole).
     * Growing both bounds keeps the margin at least `Shell` on all six sides.
     */
    inline void AlignWindowForCoverage(FLODWindow& Window, int32 MaxLod, int32 AlignMode = 0)
    {
        const int32 Align = CoverageAlignment(Window.LOD, MaxLod, AlignMode);
        for (int32 a = 0; a < 3; ++a)
        {
            Window.Lo[a] = AlignDown(Window.Lo[a], Align);
            Window.Hi[a] = AlignUp(Window.Hi[a], Align);
        }
    }

    /**
     * How many chunks of `Coarse` lie between the finer window and the window that has to cover the
     * region outside it, taken as the smallest of the six gaps. This is the shell thickness the
     * watertight contract asks for: the interface between a LOD-L chunk and the level below it is
     * only watertight when a resident LOD-(L-1) chunk exists on that interface, and that chunk exists
     * only while this margin is at least 1. A margin of 0 means a coarse chunk touches a region that
     * only finer chunks cover, which is the two-level contact `ComputeTransitionMask` cannot express.
     *
     * Windows are in their own absolute chunk indices, so the finer bounds are converted to the
     * coarser unit before comparing them.
     */
    inline int32 WindowNestingMargin(const FLODWindow& Coarse, const FLODWindow& Fine)
    {
        if (Coarse.LOD <= Fine.LOD) return 0;
        const int32 S = 1 << (Coarse.LOD - Fine.LOD);
        int32 Margin = MAX_int32;
        for (int32 a = 0; a < 3; ++a)
        {
            Margin = FMath::Min(Margin, FloorDiv(Fine.Lo[a], S) - Coarse.Lo[a]);
            Margin = FMath::Min(Margin, Coarse.Hi[a] - CeilDiv(Fine.Hi[a], S));
        }
        return Margin;
    }

    /**
     * Grow each coarser window until at least `MinMargin` of its own chunks are left between it and the
     * window of the level below, on all six sides.
     *
     * This is the part a shell count alone cannot promise. Coverage is decided by the *finer* window, so
     * an LOD-(L-1) chunk whose volume the LOD-(L-2) window contains is dropped no matter how the LOD-(L-1)
     * window itself is bounded; if the LOD-(L) window ends at the same plane, the resident LOD-L chunk at
     * that plane has no LOD-(L-1) neighbour to stitch against while chunks two levels finer are right
     * there. The mesher then either builds a plain coarse face against a plain fine face (cracks) or fails
     * BuildFineFace and skips the whole face group (a hole). Requiring one whole chunk of margin makes the
     * interface between neighbouring levels exist everywhere, which is what `LODShellChunks >= 2` was
     * really standing in for, and it lets a shell of 1 be used on purpose instead of by accident.
     *
     * Only the coarser window moves, and only outward in steps of its own coverage alignment, so its bounds
     * stay multiples of that alignment and no chunk of any coarser level is left half covered.
     */
    inline void EnsureNestingMargin(TArray<FLODWindow>& Windows, int32 MaxLod, int32 AlignMode = 0,
        int32 MinMargin = 1)
    {
        for (int32 L = 1; L < Windows.Num(); ++L)
        {
            const int32 Align = FMath::Max(1, CoverageAlignment(L, MaxLod, AlignMode));
            for (int32 a = 0; a < 3; ++a)
            {
                const int32 FootLo = FloorDiv(Windows[L - 1].Lo[a], 2);
                const int32 FootHi = CeilDiv(Windows[L - 1].Hi[a], 2);
                while (FootLo - Windows[L].Lo[a] < MinMargin) Windows[L].Lo[a] -= Align;
                while (Windows[L].Hi[a] - FootHi < MinMargin) Windows[L].Hi[a] += Align;
            }
        }
    }

    // ============================ transition mask ============================

    /**
     * Bit Face is set when face Face of Key carries a transition layer, i.e. when all four
     * LOD-(L-1) chunks across that face are available. IsLoaded is any callable taking a
     * const FChunkKey& and returning bool. LOD0 chunks never have a transition layer.
     */
    template <typename FIsLoaded>
    inline uint8 ComputeTransitionMask(const FChunkKey& Key, FIsLoaded IsLoaded)
    {
        uint8 Mask = 0;
        if (Key.LOD <= 0) return Mask;

        for (int32 Face = 0; Face < FaceCount; ++Face)
        {
            FChunkKey Fine[4];
            FineFaceChunks(Key, Face, Fine);

            bool bAll = true;
            for (int32 i = 0; i < 4; ++i)
            {
                if (!IsLoaded(Fine[i])) { bAll = false; break; }
            }
            if (bAll) Mask |= (uint8)(1u << Face);
        }
        return Mask;
    }

    /**
     * Thickness in LOD0 voxels of the transition layer of a LOD chunk.
     *
     * The layer is a slab of one-cell-thick transition cells, so its depth equals the fine
     * voxel edge = half a coarse cell. Half a coarse cell is also what makes the half-resolution
     * face of the layer land exactly on a coarse lattice plane when ChunkSize is even; the
     * simulator validates half a cell, ChunkSize-scale widths down to zero thickness.
     */
    FORCEINLINE int32 TransitionWidthL0(int32 LOD)
    {
        return Step(LOD) >> 1;
    }

    /**
     * Chunk-local position of a coarse lattice point, in LOD0 voxels (rule 4 above).
     *
     * @param I,J,K  Chunk-local coarse lattice indices, 0..ChunkSize on a real cell corner.
     *               Indices outside that range (the halo used for gradients) are never moved.
     * @param Mask   Transition mask of this chunk (ComputeTransitionMask).
     * @param LOD    LOD of this chunk.
     *
     * A boundary point is moved to the half-resolution plane only when every face touching
     * it is transitioned; otherwise it keeps the primary position so a same-LOD neighbour
     * computes the same vertex.
     */
    FORCEINLINE void LatticeLocalL0(int32 I, int32 J, int32 K, uint8 Mask, int32 LOD, int32 Out[3])
    {
        const int32 S = Step(LOD);
        Out[0] = I * S;
        Out[1] = J * S;
        Out[2] = K * S;

        if (Mask == 0 || LOD <= 0) return;

        const int32 N = VoxelConfig::ChunkSize;
        int32 Faces = 0;
        if (I == 0) Faces |= (1 << NegX);
        else if (I == N) Faces |= (1 << PosX);
        if (J == 0) Faces |= (1 << NegY);
        else if (J == N) Faces |= (1 << PosY);
        if (K == 0) Faces |= (1 << NegZ);
        else if (K == N) Faces |= (1 << PosZ);
        if (Faces == 0) return;

        // Primary position whenever any face at this point is shared with a same-LOD chunk.
        if ((Faces & Mask) != Faces) return;

        const int32 W = TransitionWidthL0(LOD);
        for (int32 Face = 0; Face < FaceCount; ++Face)
        {
            if (!(Faces & (1 << Face))) continue;
            int32 Axis, Sign;
            AxisAndSign(Face, Axis, Sign);
            Out[Axis] -= Sign * W;      // inward, onto the half-resolution plane
        }
    }

    // ============================ the crossing interpolation ============================

    /**
     * The point where the density between two lattice endpoints crosses zero, evaluated in the
     * direction-independent barycentric form (WB * A - WA * B) / (WB - WA).
     *
     * Every mesher path solves the same edge: the regular one from two int8 chunk weights, the
     * transition slab from the fine face grid that holds those very same lattice values at the same
     * world positions. Solving it twice in float left the two sides of a seam ~1e-3 cm apart, which is
     * harmless at a 1/64-voxel tolerance but is the noise margin that made a real crack impossible to
     * tell apart from a rounding accident - and it is why the strict 1/1024 probe had to be dropped.
     * Double precision, and this is the only place the crossing is solved.
     *
     * Sharing the solver is only half of it; the endpoints have to be the same numbers too, which is
     * what L0Global does (see the chunk origin note below). Even with identical endpoints and identical
     * weights, the textbook form t = -WA / (WB - WA) followed by A + T * (B - A) is *not* bitwise
     * symmetric: the far end of the same edge evaluates t' = -WB / (WA - WB) and B + T' * (A - B), and
     * fl(-WB / -Den) is not 1 - fl(-WA / Den) for most weight pairs, so the two sides round different
     * doubles and land on different floats one ulp apart. Algebraically the same point, bit-for-bit two
     * vertices - which is exactly what the watertight contract forbids.
     *
     * The barycentric form is antisymmetric in (A, WA) <-> (B, WB) under round-to-nearest IEEE: the two
     * products are the same two products, fl(X - Y) == -fl(Y - X), and (-N) / (-D) == N / D bit for
     * bit, so both ends produce the identical double and the identical float. It is also the better
     * conditioned form here: a straddling pair has opposite signs, so the subtraction adds two
     * magnitudes instead of cancelling nearly equal ones.
     *
     * @param A, B    Endpoint positions in the shared LOD0 lattice (see L0Global).
     * @param WA, WB  The densities at A and at B (int8, -127..127). Keeping each weight attached to its
     *                own endpoint is what makes the antisymmetry above hold.
     * @param Scale   1.0 for a lattice position, VoxelSize for a position in the component's local
     *                space. Every mesher path uses this helper, so the scale multiply and the single
     *                rounding to float happen the same way on both sides of a seam.
     */
    FORCEINLINE FVector3f LatticeCrossPoint(const double A[3], const double B[3], int32 WA, int32 WB, double Scale = 1.0)
    {
        const double Den = (double)WB - (double)WA;

        // Equal weights cannot cross; this is the mid-edge degenerate case the caller's zero-area
        // filter then removes. Written as (A + B) * 0.5 it is symmetric too, so a chunk and its
        // neighbour still agree - which A + (B - A) * 0.5 from one side and B + (A - B) * 0.5 from the
        // other would not be.
        if (Den == 0.0)
        {
            return FVector3f(
                (float)((A[0] + B[0]) * 0.5 * Scale),
                (float)((A[1] + B[1]) * 0.5 * Scale),
                (float)((A[2] + B[2]) * 0.5 * Scale));
        }

        // A zero density means the surface passes exactly through that endpoint, and the crossing has
        // to stay exactly on the lattice point: the finer chunk on the far side of the seam emits that
        // lattice vertex itself, so anything but the endpoint itself is a crack by definition. (WB * A)
        // / WB is not A in floating point, so these two cases return the endpoint untouched - which is
        // also what -WA / (WB - WA) used to produce.
        if (WA == 0)
        {
            return FVector3f((float)(A[0] * Scale), (float)(A[1] * Scale), (float)(A[2] * Scale));
        }
        if (WB == 0)
        {
            return FVector3f((float)(B[0] * Scale), (float)(B[1] * Scale), (float)(B[2] * Scale));
        }

        return FVector3f(
            (float)(((double)WB * A[0] - (double)WA * B[0]) / Den * Scale),
            (float)(((double)WB * A[1] - (double)WA * B[1]) / Den * Scale),
            (float)(((double)WB * A[2] - (double)WA * B[2]) / Den * Scale));
    }

    /**
     * A chunk corner in the shared LOD0 lattice, all three axes.
     *
     * Chunk-local lattice indices are relative to the chunk that owns them, so the coarse chunk and
     * the fine chunk across the same face write different numbers for the same world point. Both
     * mesher paths therefore fold this origin in *before* interpolating and scaling: the two sides of
     * a seam end up evaluating the same double, and one rounding to float instead of two (the local
     * product, then the float chunk offset) leaves them a float ulp apart at ~740 m from the origin -
     * under the 1/1024 voxel probe that was enough to land on opposite sides of a tolerance bin and
     * read as a crack.
     */
    FORCEINLINE FIntVector L0OriginVector(const FChunkKey& Key)
    {
        return FIntVector(L0Origin(Key, 0), L0Origin(Key, 1), L0Origin(Key, 2));
    }

    /** Chunk-local LOD0 indices lifted into that shared lattice space. */
    FORCEINLINE void L0Global(const int32 Local[3], const FIntVector& Origin, double Out[3])
    {
        for (int32 a = 0; a < 3; ++a)
        {
            Out[a] = (double)Local[a] + (double)Origin[a];
        }
    }

    // ============================ high-resolution face samples ============================

    /**
     * One face of a coarse chunk resampled on the lattice of the next finer LOD.
     *
     * Weights[U * SamplesPerRow + V], U along TangentAxes(Face).UAxis, V along VAxis, with
     * U, V counting fine voxels over the whole face: 0 .. 2 * ChunkSize (129 samples).
     * Filled from the 4 LOD-(L-1) chunks across the face, so it is exactly the data those
     * chunks mesh with - which is why the seam closes with no extra work.
     */
    struct FTransitionFineFace
    {
        static constexpr int32 SamplesPerRow = VoxelConfig::ChunkSize * 2 + 1;    // 129
        static constexpr int32 SampleCount = SamplesPerRow * SamplesPerRow;       // 16641

        TArray<int8> Weights;

        FORCEINLINE bool IsValid() const { return Weights.Num() == SampleCount; }
        FORCEINLINE int8 Get(int32 U, int32 V) const { return Weights[U * SamplesPerRow + V]; }
    };

    /** The face grids of one chunk, one per transitioned face. */
    struct FTransitionFaceData
    {
        FTransitionFineFace Face[FaceCount];

        void Reset()
        {
            for (int32 f = 0; f < FaceCount; ++f) Face[f].Weights.Reset();
        }
        FORCEINLINE const FTransitionFineFace* Get(int32 FaceIndex) const
        {
            return (FaceIndex >= 0 && FaceIndex < FaceCount && Face[FaceIndex].IsValid())
                ? &Face[FaceIndex] : nullptr;
        }
    };

    /**
     * Resample face Face of a LOD L chunk onto the LOD-(L-1) lattice (rule 5).
     *
     * @param Fine  The 4 chunks from FineFaceChunks(Key, Face, ...); a null entry makes the
     *              whole face invalid (a partial face would tear the seam).
     */
    inline bool BuildFineFace(const FChunkKey& Key, int32 Face,
        const FVoxelChunkData* Fine[4], FTransitionFineFace& Out)
    {
        if (Key.LOD <= 0 || Face < 0 || Face >= FaceCount) return false;

        FChunkKey FineKeys[4];
        FineFaceChunks(Key, Face, FineKeys);
        for (int32 i = 0; i < 4; ++i)
        {
            if (!Fine[i]) return false;
        }

        const int32 N = VoxelConfig::ChunkSize;
        const int32 M = FTransitionFineFace::SamplesPerRow;
        const int32 S = Step(Key.LOD);
        const int32 FS = S >> 1;
        const int32 Off = VoxelConfig::PaddedOffset;

        int32 Axis, Sign;
        AxisAndSign(Face, Axis, Sign);
        int32 UAxis, VAxis;
        TangentAxes(Face, UAxis, VAxis);

        const int32 PlaneL0 = (Sign > 0) ? L0End(Key, Axis) : L0Origin(Key, Axis);
        const int32 U0 = L0Origin(Key, UAxis);
        const int32 V0 = L0Origin(Key, VAxis);

        Out.Weights.SetNumUninitialized(FTransitionFineFace::SampleCount);
        int8* Dst = Out.Weights.GetData();

        for (int32 u = 0; u < M; ++u)
        {
            const int32 qu = (u < N) ? 0 : 1;
            const int32 LU0 = U0 + u * FS;

            for (int32 v = 0; v < M; ++v)
            {
                const int32 qv = (v < N) ? 0 : 1;
                const int32 LV0 = V0 + v * FS;

                const int32 Slot = qu * 2 + qv;
                const FVoxelChunkData& Src = *Fine[Slot];
                const FChunkKey& SrcKey = FineKeys[Slot];

                int32 C[3];
                C[Axis] = (PlaneL0 - L0Origin(SrcKey, Axis)) / FS;
                C[UAxis] = (LU0 - L0Origin(SrcKey, UAxis)) / FS;
                C[VAxis] = (LV0 - L0Origin(SrcKey, VAxis)) / FS;

                // Every sample must fall inside the source chunk's lattice (0..N) or its halo.
                if (C[0] < -Off || C[0] > N + Off ||
                    C[1] < -Off || C[1] > N + Off ||
                    C[2] < -Off || C[2] > N + Off)
                {
                    Dst[u * M + v] = 1;      // air: keeps the case index well defined
                    continue;
                }

                Dst[u * M + v] = Src.At(C[0], C[1], C[2]).Weight;
            }
        }
        return true;
    }

    /**
     * High-resolution weight of a coarse lattice point that sits on a transitioned plane.
     *
 * Used by the regular mesher for its boundary lattice points so it cuts shared edges with
     * exactly the weights the transition layer and the fine chunk use (rule 5).
     *
     * @param Lat  Chunk-local coarse lattice indices.
     * @return     false when the point is not on any transitioned plane (use the chunk's own).
     */
    FORCEINLINE bool PlaneWeight(const FTransitionFaceData& Data, const int32 Lat[3],
        uint8 Mask, int32 LOD, int8& OutWeight)
    {
        if (Mask == 0 || LOD <= 0) return false;

        const int32 N = VoxelConfig::ChunkSize;
        const int32 M = FTransitionFineFace::SamplesPerRow;

        for (int32 Face = 0; Face < FaceCount; ++Face)
        {
            if (!(Mask & (1 << Face))) continue;

            int32 Axis, Sign;
            AxisAndSign(Face, Axis, Sign);
            const int32 Boundary = (Sign > 0) ? N : 0;
            if (Lat[Axis] != Boundary) continue;

            int32 UAxis, VAxis;
            TangentAxes(Face, UAxis, VAxis);
            const int32 U = Lat[UAxis] << 1;      // fine index along UAxis
            const int32 V = Lat[VAxis] << 1;
            if (U < 0 || U >= M || V < 0 || V >= M) continue;

            const FTransitionFineFace* Grid = Data.Get(Face);
            if (!Grid) continue;

            OutWeight = Grid->Get(U, V);
            return true;
        }
        return false;
    }
}

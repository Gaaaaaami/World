// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "VoxelChunkData.h"      // required: the mesher works on FVoxelChunkData
#include "VoxelMeshData.h"
#include "VoxelLODUtil.h"        // required: transition mask, face grids, lattice positions

/**
 * Transvoxel mesher.
 *
 * LOD0 is the plain case: regular cells only. A chunk of LOD L > 0 keeps its regular cells
 * and adds a one-cell-thick slab of transition cells on every face flagged in its
 * transition mask, so the coarse surface meets the finer chunk on the far side exactly.
 * The whole policy (window alignment, transition mask, primary/secondary lattice positions,
 * high-resolution plane weights) is documented in VoxelLODUtil.h and proven watertight by
 * Tools/tv_lod3.py.
 *
 * Positions written to FVoxelMeshData are absolute in the component's own space: every path folds
 * the chunk origin into the lattice interpolation (see VoxelLOD::L0OriginVector / L0Global), so a
 * crossing is rounded to float once, at its final magnitude, and the coarse side of an LOD seam and
 * the fine side of that seam land on the same float. The caller must NOT add the chunk origin again.
 * The only per-chunk input the mesher needs is ChunkOriginL0, that chunk's corner in the shared
 * LOD0 lattice.
 *
 * Shading normals are no longer sampled from the density field: every generation path ends
 * with a geometry pass that rewrites FVoxelMeshData::Normals from the triangles it just
 * emitted. See EVoxelNormalSource and the console variable VoxelTerrain.NormalSource.
 */

/**
 * Where a chunk mesh takes its shading normals.
 *
 * The old source was a central difference of the clamped int8 density field, taken at the
 * rounded lattice point nearest to a crossing. That field is quantised, it is sampled once
 * per lattice cell, and it does not describe the triangles it shades: on a smooth slope the
 * normal steps from cell to cell, which is what a stripe / zebra pattern on screen is made of.
 * VoxelTerrain.NormalCheck measures the difference on the shipped terrain: the legacy field
 * disagrees with its own geometry by 1.5 / 3.7 / 7.7 degrees mean at LOD0 / LOD1 / LOD2 (an early
 * build of that check reported ~140 degrees, but it was comparing against the opposite triangle
 * winding), and 6.6 percent of the flat mesh edges carried a normal step of 15 degrees or more.
 */
enum class EVoxelNormalSource : uint8
{
    /**
     * Default. The normal of a vertex is the area-weighted average of the planes of the
     * triangles that actually use it, so a stored normal can no longer disagree with its own
     * geometry. Keeps the shared vertex layout (about two triangles per vertex), so the memory
     * cost is a second pass over the index buffer.
     */
    FaceNormal = 0,

    /**
     * Literal one-normal-per-triangle shading: every triangle is given its own three vertices,
     * each carrying that triangle's plane normal. Nothing is smoothed across an edge, which is
     * the flat / faceted look, at three vertices per triangle instead of the shared two -
     * about six times the vertex memory, and it also triples the per-vertex vegetation sample.
     */
    FlatFaceNormal = 1,

    /**
     * Legacy behaviour, kept only to A/B the two above: the central difference of the density
     * field described above.
     */
    DensityGradient = 2,

    /**
     * FaceNormal, except that a vertex shares its vote sum with every vertex of the chunk mesh that
     * sits on the *same* position. Two things make that necessary and neither is visible from
     * inside one mesh:
     *
     *  - A chunk's regular cells and its transition slab are meshed by different code with
     *    different crossing caches, and they write the same position twice: the watertight contract
     *    puts the regular boundary layer's vertex and the slab's vertex at one point. ApplyFaceNormals
     *    averages the triangles that use a vertex *index*, so the regular vertex only ever hears
     *    the regular triangles and the slab vertex only the slab ones, and the two disagree. That
     *    disagreement is the hard edge at the transition band; VoxelTerrain.SeamCheck measures it.
     *  - The same happens across a chunk boundary, where a coarse chunk's slab and the finer chunk
     *    on the far side of the interface plane meet.
     *
     * Only Normals is written. Positions, indices and the lattice arithmetic are untouched, so a
     * mesh built this way is exactly as watertight as one built with FaceNormal - VoxelTerrain
     * .AutoSelfTest / VoxelTerrain.WatertightCheck is the proof, not this comment.
     *
     * The pass has to run after the whole chunk is meshed, slab included, which is why this mode
     * skips the per-face pass of GenerateTransitionFace and the component runs one pass per chunk.
     */
    FaceNormalWelded = 3
};

/**
 * How EVoxelNormalSource::FaceNormalWelded finds the vertices that share a position.
 *
 * Both groupings accumulate a vertex's votes in ascending vertex-index order, so they write bitwise
 * identical normals and differ only in cost and in peak allocation. Both stay selectable because
 * the whole question is what welding a chunk mesh costs: a hash table over a few tens of thousands
 * of positions versus sorting the same few tens of thousands. VoxelTerrain.NormalWeld 0 = hash,
 * 1 = sort.
 */
enum class EVoxelNormalWeldMethod : uint8
{
    /** Accumulate in a hash table keyed by the position bits while walking the vertices. */
    Hash = 0,

    /** Sort the vertex indices by that key, then scan each run of equal keys. */
    Sort = 1,

    /** Take it from VoxelTerrain.NormalWeld. */
    Auto = 2
};

class VOXELTERRAIN_API FTransvoxelMesher
{
public:
    /**
     * Read / write the normal source of every following meshing call.
     *
     * The value lives in the console variable VoxelTerrain.NormalSource (0 / 1 / 2), so it can
     * be changed from the console or a config file without a rebuild. Chunks that are already
     * meshed keep their old normals until they are re-meshed - VoxelTerrain.RebuildChunks drops
     * and re-requests everything that is resident.
     */
    static EVoxelNormalSource GetNormalSource();
    static void SetNormalSource(EVoxelNormalSource InSource);

    /**
     * Which grouping FaceNormalWelded uses (VoxelTerrain.NormalWeld, 0 hash / 1 sort). Resolved to
     * Hash or Sort, never to Auto.
     */
    static EVoxelNormalWeldMethod GetNormalWeldMethod();

    /**
     * Streaming path: the regular cells of a whole chunk.
     *
     * @param LOD              LOD of the chunk; a cell edge is VoxelSize << LOD.
     * @param TransitionMask   Bit per face from VoxelLOD::ComputeTransitionMask; the outer
     *                         cell layer is scaled (not skipped) on those faces.
     * @param FineFaces        High-resolution samples of those faces (needed whenever
     *                         TransitionMask is non-zero; nullptr for LOD0).
     * @param ChunkOriginL0    This chunk's corner in the shared LOD0 lattice, folded into every
     *                         vertex so the mesh is written in the component's space.
     */
    static void GenerateRegular(const FVoxelChunkData& Chunk,
        float VoxelSize,
        int32 LOD,
        uint8 TransitionMask,
        const VoxelLOD::FTransitionFaceData* FineFaces,
        const FIntVector& ChunkOriginL0,
        FVoxelMeshData& Out);

    /**
     * Transition slab covering face Face of a LOD L chunk (Transvoxel section 4.2 - 4.5).
     *
     * Appends to Out; call after GenerateRegular so the slab shares the chunk's vertex pool.
     * Does nothing when that face has no high-resolution data.
     *
     * @param TransitionMask Full mask of the chunk, not just this face: a half-resolution
     *                       corner position follows the same primary/secondary rule the
     *                       regular mesher uses for the same lattice point.
     */
    static void GenerateTransitionFace(const FVoxelChunkData& Chunk,
        const VoxelLOD::FTransitionFaceData& FineFaces,
        int32 Face,
        uint8 TransitionMask,
        float VoxelSize,
        int32 LOD,
        const FIntVector& ChunkOriginL0,
        FVoxelMeshData& Out);

    /**
     * Editing path: rebuild only the cell range that changed (LOD0 chunks, world-space
     * positions, in-place vertex cleanup).
     *
     * ChunkWorldOrigin is the same corner in cm, used to map the existing world-space vertices
     * back to cell indices; ChunkOriginL0 is that corner in LOD0 lattice indices, used to put the
     * new crossings through the same arithmetic an untouched neighbour used for its half of the
     * shared edge.
     */
    static void GenerateRegularPartial(
        const FVoxelChunkData& Chunk,
        float VoxelSize,
        const FVector3f& ChunkWorldOrigin,
        const FIntVector& ChunkOriginL0,
        const FIntVector& CellMin,
        const FIntVector& CellMax,
        FVoxelMeshData& InOut);

    /**
     * Geometry pass: rewrite Mesh.Normals[FirstVertex...] as the area-weighted average of the
     * planes of the triangles Mesh.Indices[FirstIndex...].
     *
     * A triangle votes with its un-normalised plane normal, whose length is twice its area, so a
     * sliver kept only to close an LOD seam cannot outvote the real triangles around a vertex.
     * Degenerate (zero-area) triangles vote nothing. The outward side is the one the density
     * grows towards, which is the side the winding of every path above already renders as the
     * front side of the surface.
     *
     * The two ranges belong together: the triangles from FirstIndex on must only reference
     * vertices from FirstVertex on. That is how the three generation paths above call it -
     * GenerateRegular and GenerateRegularPartial recompute the whole mesh (the partial one has
     * just deleted triangles, so the normals its kept vertices carry are stale), and
     * GenerateTransitionFace only touches the slab it appended to the shared vertex pool.
     */
    static void ApplyFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex);

    /**
     * The same vote sum as ApplyFaceNormals, with the vertices that share a position welded: a
     * position key is the bit pattern of the stored FVector3f (FVertexPosKey), every vertex with
     * that key accumulates into one sum, and the normalised result is written back to all of them.
     *
     * Bitwise identity is the criterion, exactly as it is for the watertight contract: the vertex a
     * regular cell and a transition slab write twice is the same bits, and a position one ulp away
     * is a crack that a shading pass must not paper over. Vertices that appear once are unaffected
     * beyond the normalisation, so a chunk without a transition band is shaded exactly as with
     * FaceNormal.
     *
     * Nothing is welded between two FVoxelMeshData buffers: two resident chunks that share a
     * position cannot see each other's accumulator, and do not need to - both sides compute the
     * same number from the same triangles on the same positions. Only the two sides of a seam that
     * are in one buffer (a chunk's regular cells and its own slab) get merged here.
     *
     * Same range convention as ApplyFaceNormals: the triangles from FirstIndex must only reference
     * vertices from FirstVertex on.
     */
    static void ApplyFaceNormalsWelded(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex,
        EVoxelNormalWeldMethod Method = EVoxelNormalWeldMethod::Auto);

    /**
     * Flat variant: every triangle in Mesh.Indices[FirstIndex...] gets its own three vertices
     * carrying its plane normal, and the crossings those triangles used to share are dropped
     * when nothing else references them any more. Triangles before FirstIndex are left alone,
     * which keeps an incremental rebuild from splitting the same geometry over and over.
     */
    static void ApplyFlatFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex);

    /**
     * Cost counters for the editing path, summed over every GenerateRegularPartial call since
     * the last reset. The split that matters is Sweep against Shading: the sweep is proportional
     * to the edited cell box, the shading pass is proportional to the whole chunk mesh, and a
     * normal source that recomputes every vertex of a chunk makes an edit cost the same as a
     * full re-mesh of that chunk. VoxelTerrain.BenchEdit reads these.
     *
     * Edits are applied on the game thread, so these are plain fields, not atomics.
     */
    struct FPartialTimings
    {
        int32   Calls = 0;
        double  SweepMs = 0.0;      // filter kept triangles + re-mesh of the edited cell box
        double  ShadingMs = 0.0;    // the ApplyFaceNormals / ApplyFlatFaceNormals pass
        int64   CellsSwept = 0;
        int64   KeptTris = 0;
        int64   NewTris = 0;
        int64   Verts = 0;
    };

    static FPartialTimings GetPartialTimings();
    static void ResetPartialTimings();
};

"""Reference simulator for the plugin's multi-LOD Transvoxel scheme (no engine needed).

Single source of truth for the C++ implementation in
  Source/VoxelTerrain/Public/VoxelLODUtil.h
  Source/VoxelTerrain/Private/TransvoxelTransition.cpp
  Source/VoxelTerrain/Private/TransvoxelMesher.cpp
  Source/VoxelTerrain/Private/VoxelTerrainComponent.cpp (streaming / LOD policy)

Conventions (identical to the engine, all coordinates in LOD0 voxels):
  * a chunk holds CH^3 cells of its own LOD; LOD L voxel size = 2^L LOD0 voxels, so a
    LOD-L chunk spans CH * 2^L LOD0 voxels and its index k covers LOD0 chunk indices
    [k * 2^L, (k + 1) * 2^L);
  * a transition layer is a one-cell-thick slab of transition cells sitting on a face of a
    coarse chunk (Lengyel section 4.5);
  * a transition cell has 13 samples but only 9 independent ones: the 3x3 grid on the
    full-resolution face (the shared plane, sampled at LOD L-1) plus the 4 corners of the
    half-resolution face, whose values are IDENTICAL to the corner samples of the full
    resolution face (thesis: "the voxel values for locations 0 and 9 are the same, as are
    those for locations 2 and A, 6 and B, and 8 and C"), which is why the case index is 9
    bits;
  * the slab has a width (a free global parameter, here = one LOD-(L-1) voxel); the coarse
    regular cells of the boundary layer are NOT dropped, they are SCALED so their outer face
    coincides with the half-resolution face of the transition cells (thesis equation 4.2,
    "secondary vertex positions");
  * the coarse chunk lattice values on the plane equal the LOD-(L-1) lattice values at the
    same world positions, because every LOD samples the same field at its own lattice and the
    coarse lattice is a subset of the fine lattice.

Streaming policy (mirrored by UVoxelTerrainComponent::BuildLODWindows):
  * every LOD window is a box aligned to 2 in its own chunk units (so no coarse chunk is ever
    partially covered by the finer window);
  * a LOD-L chunk is dropped when the LOD-(L-1) window covers it completely (no double mesh);
  * a face is meshed with a transition layer iff the 4 LOD-(L-1) chunks on the far side of its
    plane are loaded; every other face keeps its regular coarse cells.

Table corner numbering (verified against transitionCornerData and the single-bit cases):
  * full-resolution corner k (0..8) sits at (u, v) = (k % 3, k / 3) on the 3x3 grid, and its
    case bit is GRID_BIT[k];
  * half-resolution corners 9, 10, 11, 12 copy the values of full-resolution corners 0, 2, 6, 8.
"""
import sys
from collections import defaultdict
from fractions import Fraction

from tv_tables import load

T = load()

CH = 8                        # cells per chunk in the test (the engine uses 64)
GRID_BIT = [0, 1, 2, 7, 8, 3, 6, 5, 4]      # transition grid corner -> case bit
COARSE_SRC = [0, 2, 6, 8]                   # table corner 9..12 -> grid corner it copies
TRANSITION_WIDTH_HALF = True                # width = half a coarse cell = one fine voxel
# (U, V, outward normal) is right handed on every face - the same convention the regular
# mesher uses, which is what keeps a single winding rule valid for all six faces.
TANGENT = {0: (2, 1), 1: (1, 2), 2: (0, 2), 3: (2, 0), 4: (1, 0), 5: (0, 1)}
TRANS_FLIP_BASE = False       # False -> reverse the winding when the high bit is NOT set


def axis_and_sign(face):
    return face >> 1, (1 if (face & 1) else -1)


def tangent_axes(face):
    return TANGENT[face]


def align_down(v, s):
    return (v // s) * s


def align_up(v, s):
    return -((-v) // s) * s


# ============================================================
# LOD windows / loaded chunk set
# ============================================================
def build_windows(radius, max_lod, shell):
    """radius = (rx, ry, rz) LOD0 chunk radius; shell = extra thickness in each LOD's units."""
    w = [[(align_down(-radius[a], 2), align_up(radius[a] + 1, 2)) for a in range(3)]]
    for L in range(1, max_lod + 1):
        prev = w[L - 1]
        row = []
        for a in range(3):
            lo = align_down(prev[a][0] // 2 - shell, 2)
            hi = align_up(prev[a][1] // 2 + shell, 2)
            row.append((lo, hi))
        w.append(row)
    return w


def covered_by_finer(key, windows):
    L = key[3]
    if L == 0:
        return False
    fine = windows[L - 1]
    for a in range(3):
        b = key[a] * 2
        if not (fine[a][0] <= b and b + 2 <= fine[a][1]):
            return False
    return True


def chunk_span(key):
    s = 1 << key[3]
    return [(key[a] * CH * s, (key[a] + 1) * CH * s) for a in range(3)]


def overlap(a, b):
    return all(a[i][0] < b[i][1] and b[i][0] < a[i][1] for i in range(3))


def collect_keys(windows, max_lod, bbox):
    keys = []
    for L in range(max_lod + 1):
        w = windows[L]
        for x in range(w[0][0], w[0][1]):
            for y in range(w[1][0], w[1][1]):
                for z in range(w[2][0], w[2][1]):
                    key = (x, y, z, L)
                    if covered_by_finer(key, windows):
                        continue
                    if bbox and not overlap(chunk_span(key), bbox):
                        continue
                    keys.append(key)
    return keys


def fine_face_keys(key, face):
    """The 4 LOD-(L-1) chunks on the far side of `face`, ordered [qu][qv] (qu -> UAxis)."""
    axis, sign = axis_and_sign(face)
    uax, vax = tangent_axes(face)
    out = []
    for qu in (0, 1):
        for qv in (0, 1):
            idx = list(key)
            idx[axis] = key[axis] * 2 + (2 if sign > 0 else -1)
            idx[uax] = key[uax] * 2 + qu
            idx[vax] = key[vax] * 2 + qv
            out.append((idx[0], idx[1], idx[2], key[3] - 1))
    return out


def transition_mask(key, loaded):
    """6-bit mask: bit `face` set when that face carries a transition layer."""
    if key[3] == 0:
        return 0
    mask = 0
    for face in range(6):
        if all(k in loaded for k in fine_face_keys(key, face)):
            mask |= 1 << face
    return mask


def transition_width(lod):
    """Distance between the full-resolution and half-resolution faces, in LOD0 voxels."""
    return (1 << lod) // 2 if TRANSITION_WIDTH_HALF else (1 << lod) - 1


def lattice_point_pos(lat, mask, lod):
    """Chunk-local LOD0 position of a coarse lattice point (thesis equations 4.2 / 4.3).

    A boundary lattice point is moved inward to make room for the transition layer (a
    "secondary position") only when EVERY block face it lies on has a transition layer.  If
    any face it lies on is shared with a same-LOD neighbour (no transition), the primary
    position is kept so that the two neighbours agree exactly.  This is the rule from
    section 4.4: the secondary position is used only when all transition cells affecting the
    vertex are rendered.
    """
    step = 1 << lod
    width = transition_width(lod)
    near = []
    for a in range(3):
        if lat[a] == 0:
            near.append(2 * a)
        if lat[a] == CH:
            near.append(2 * a + 1)
    all_trans = all(mask & (1 << f) for f in near)
    pos = []
    for a in range(3):
        v = lat[a] * step
        if all_trans:
            if lat[a] == 0 and (mask & (2 * a)):
                v = width
            elif lat[a] == CH and (mask & (2 * a + 1)):
                v = CH * step - width
        pos.append(v)
    return pos


# ============================================================
# Meshing (chunk-local LOD0 voxel units; the caller adds the chunk origin)
# ============================================================
def interp(wa, wb):
    wa, wb = Fraction(wa), Fraction(wb)
    den = wb - wa
    return Fraction(1, 2) if den == 0 else -wa / den


CORNER = [(0, 0, 0), (1, 0, 0), (0, 1, 0), (1, 1, 0),
          (0, 0, 1), (1, 0, 1), (0, 1, 1), (1, 1, 1)]


def generate_regular(data_at, lod, mask, out):
    """Regular cells of one chunk. Boundary cells are scaled where mask transitions."""
    cache = {}
    vlist, tlist = out
    for x in range(CH):
        for y in range(CH):
            for z in range(CH):
                lat = [(x + c[0], y + c[1], z + c[2]) for c in CORNER]
                w = [data_at(*l) for l in lat]
                case = 0
                for c in range(8):
                    if w[c] < 0:
                        case |= 1 << c
                if case == 0 or case == 255:
                    continue
                ppos = [lattice_point_pos(l, mask, lod) for l in lat]
                counts, tris = T["regular_data"][T["regular_class"][case]]
                verts = []
                for e in T["regular_vertex"][case]:
                    if e == 0:
                        break
                    a, b = (e >> 4) & 0xF, e & 0xF
                    la, lb = lat[a], lat[b]
                    if la[0] != lb[0]:
                        d, start = 0, (min(la[0], lb[0]), la[1], la[2])
                    elif la[1] != lb[1]:
                        d, start = 1, (la[0], min(la[1], lb[1]), la[2])
                    else:
                        d, start = 2, (la[0], la[1], min(la[2], lb[2]))
                    key_ = (start, d)
                    idx = cache.get(key_)
                    if idx is None:
                        t = interp(w[a], w[b])
                        pa, pb = ppos[a], ppos[b]
                        idx = len(vlist)
                        vlist.append(tuple(Fraction(pa[i]) + (pb[i] - pa[i]) * t
                                           for i in range(3)))
                        cache[key_] = idx
                    verts.append(idx)
                for k in range(counts & 0x0F):
                    i0, i1, i2 = tris[k * 3], tris[k * 3 + 1], tris[k * 3 + 2]
                    tlist.append((verts[i0], verts[i2], verts[i1]))


def make_chunk_reader(key, weight):
    """Voxel value at a chunk-local lattice index, in that chunk's own LOD units (halo allowed)."""
    lod = key[3]
    step = 1 << lod
    origin = tuple(key[a] * CH * step for a in range(3))
    def read(x, y, z):
        return weight((origin[0] + x * step, origin[1] + y * step, origin[2] + z * step))
    return read


def build_fine_face(key, face, fine_readers):
    """(2*CH+1)^2 LOD-(L-1) weights of the face plane, indexed by fine lattice steps."""
    axis, sign = axis_and_sign(face)
    uax, vax = tangent_axes(face)
    local_a = CH if sign < 0 else 0
    M = 2 * CH + 1
    grid = [0] * (M * M)
    for tu in range(M):
        for tv in range(M):
            reader = fine_readers[min(tu // CH, 1) * 2 + min(tv // CH, 1)]
            if reader is None:
                continue
            local = [0, 0, 0]
            local[axis] = local_a
            local[uax] = tu - min(tu // CH, 1) * CH
            local[vax] = tv - min(tv // CH, 1) * CH
            grid[tu * M + tv] = reader(*local)
    return grid


def generate_transition(fine_grid, lod, face, mask, out):
    """Transition layer of one face. fine_grid[(2*cu + u) * M + (2*cv + v)], u/v in 0..2."""
    step = 1 << lod
    fine_step = step // 2
    axis, sign = axis_and_sign(face)
    uax, vax = tangent_axes(face)
    plane = 0 if sign < 0 else CH * step          # full-resolution face (the shared plane)
    M = 2 * CH + 1
    cache_plane, cache_half = {}, {}
    vlist, tlist = out

    for cu in range(CH):
        for cv in range(CH):
            w = [0] * 13
            # 9 full-resolution samples, corner k at (u, v) = (k % 3, k / 3)
            fpos = []
            for k in range(9):
                gu, gv = 2 * cu + (k % 3), 2 * cv + (k // 3)
                fpos.append((gu, gv))
                w[k] = fine_grid[gu * M + gv]
            # 4 half-resolution corners copy the full-resolution corner values
            cpos = []
            for m in range(4):
                k = COARSE_SRC[m]
                w[9 + m] = w[k]
                gu = cu + (1 if k % 3 == 2 else 0)
                gv = cv + (1 if k // 3 == 2 else 0)
                cpos.append((gu, gv))

            case = 0
            for k in range(9):
                if w[k] < 0:
                    case |= 1 << GRID_BIT[k]
            if case in (0, 511):
                continue

            cf = T["trans_class"][case]
            counts, tris = T["trans_data"][cf & 0x7F]
            flip = bool(cf & 0x80)

            def corner_pos(e):
                if e < 9:
                    # full-resolution face: never moved, fine lattice spacing
                    p = [0, 0, 0]
                    p[axis] = plane
                    p[uax] = fpos[e][0] * fine_step
                    p[vax] = fpos[e][1] * fine_step
                    return p
                # half-resolution face: same primary/secondary rule as regular cells, so the
                # coarse side of a transition layer agrees with the coarse mesh exactly
                lat = [0, 0, 0]
                lat[axis] = 0 if sign < 0 else CH
                lat[uax] = cpos[e - 9][0]
                lat[vax] = cpos[e - 9][1]
                return lattice_point_pos(lat, mask, lod)

            verts = []
            for e in T["trans_vertex"][case]:
                if e == 0:
                    break
                a, b = (e >> 4) & 0xF, e & 0xF
                ga, gb = (fpos[a], fpos[b]) if a < 9 else (cpos[a - 9], cpos[b - 9])
                if ga[0] != gb[0]:
                    d = 0
                elif ga[1] != gb[1]:
                    d = 1
                else:
                    continue
                if a < 9:
                    cache = cache_plane
                    key_ = (0, min(ga[0], gb[0]) if d == 0 else ga[0],
                            min(ga[1], gb[1]) if d == 1 else ga[1], d)
                else:
                    cache = cache_half
                    key_ = (1, min(ga[0], gb[0]) if d == 0 else ga[0],
                            min(ga[1], gb[1]) if d == 1 else ga[1], d)
                idx = cache.get(key_)
                if idx is None:
                    pa, pb = corner_pos(a), corner_pos(b)
                    t = interp(w[a], w[b])
                    idx = len(vlist)
                    vlist.append(tuple(Fraction(pa[i]) + (pb[i] - pa[i]) * t
                                       for i in range(3)))
                    cache[key_] = idx
                verts.append(idx)

            for k in range(counts & 0x0F):
                i0, i1, i2 = tris[k * 3], tris[k * 3 + 1], tris[k * 3 + 2]
                rev = flip if TRANS_FLIP_BASE else (not flip)
                if rev:
                    tlist.append((verts[i0], verts[i1], verts[i2]))
                else:
                    tlist.append((verts[i0], verts[i2], verts[i1]))


# ============================================================
# Terrain (integer SDF over LOD0 voxel coordinates)
# ============================================================
def sdf_box(x, y, z, xr, yr, zr):
    return max(xr[0] - x, x - xr[1], yr[0] - y, y - yr[1], zr[0] - z, z - zr[1])


def sdf_sphere(x, y, z, c, r):
    return (x - c[0]) ** 2 + (y - c[1]) ** 2 + (z - c[2]) ** 2 - r * r


def make_terrain():
    """Features placed to cross every interface the window layout produces.

    Coordinates are LOD0 voxels.  With CH = 8 the LOD0 window is [-16, 32), so x = 16 is a
    LOD0/LOD1 interface plane and x = 48 is a LOD1/LOD2 interface plane.
    """
    feats = [
        lambda x, y, z: sdf_sphere(x, y, z, (10, 10, 10), 6),
        lambda x, y, z: sdf_sphere(x, y, z, (11, 13, 11), 3),
        lambda x, y, z: sdf_sphere(x, y, z, (20, 12, 12), 4),
        lambda x, y, z: sdf_sphere(x, y, z, (26, 10, 10), 7),
        lambda x, y, z: sdf_sphere(x, y, z, (26, 26, 26), 5),
        lambda x, y, z: sdf_box(x, y, z, (4, 36), (20, 28), (10, 14)),
        lambda x, y, z: sdf_sphere(x, y, z, (52, 20, 20), 10),
        lambda x, y, z: sdf_sphere(x, y, z, (60, 34, 20), 6),
        lambda x, y, z: sdf_sphere(x, y, z, (92, 24, 24), 8),
        lambda x, y, z: sdf_box(x, y, z, (84, 100), (16, 24), (16, 40)),
    ]
    # The 4x scaling plus the +1 offset keeps every sample off the isosurface while the sign
    # pattern stays the same, so no cell or transition block is degenerate.
    return lambda p: 4 * min(f(*p) for f in feats) + 1


# ============================================================
# Driver
# ============================================================
def mesh_all(keys, weight, owners=None):
    loaded = set(keys)
    verts, tris = [], []
    stats = defaultdict(int)
    OWNERS = [] if owners is not None else None
    for key in keys:
        lod = key[3]
        span = chunk_span(key)
        origin = tuple(span[a][0] for a in range(3))
        mask = transition_mask(key, loaded)
        local_v, local_t = [], []
        coarse_at = make_chunk_reader(key, weight)
        generate_regular(coarse_at, lod, mask, (local_v, local_t))
        ntrans = 0
        if lod:
            for face in range(6):
                if not (mask & (1 << face)):
                    continue
                readers = [make_chunk_reader(k, weight) if k in loaded else None
                           for k in fine_face_keys(key, face)]
                if any(r is None for r in readers):
                    continue
                grid = build_fine_face(key, face, readers)
                before = len(local_t)
                generate_transition(grid, lod, face, mask, (local_v, local_t))
                ntrans += len(local_t) - before
        base = len(verts)
        verts.extend(tuple(Fraction(p[i]) + Fraction(origin[i]) for i in range(3))
                     for p in local_v)
        tris.extend((a + base, b + base, c + base) for a, b, c in local_t)
        stats[lod] += len(local_t)
        stats[("trans", lod)] += ntrans
        if OWNERS is not None:
            OWNERS.extend([key] * len(local_t))
    if owners is not None:
        owners.extend(OWNERS)
    return verts, tris, stats


def dedupe(verts, tris):
    """Drop zero-area triangles (duplicated positions); flat transition cells produce them."""
    out = []
    for t in tris:
        a, b, c = t
        if verts[a] == verts[b] or verts[b] == verts[c] or verts[a] == verts[c]:
            continue
        out.append(t)
    return out


def check(verts, tris, outer=None):
    """Manifold test: every internal undirected edge used exactly twice, winding cancelling.

    `outer` = list of (lo, hi) LOD0 ranges of the loaded region.  Edges on the outer
    boundary of that region have no neighbour on the other side and are skipped."""
    ec = defaultdict(int)
    ed = defaultdict(int)
    for a, b, c in tris:
        for p, q in ((a, b), (b, c), (c, a)):
            P, Q = verts[p], verts[q]
            if P == Q:
                ec[("__degenerate__", 0)] += 1
                continue
            key = (P, Q) if P < Q else (Q, P)
            ec[key] += 1
            ed[key] += 1 if key[0] == P else -1

    def on_outer(p):
        return any(p[i] == outer[i][0] or p[i] == outer[i][1] for i in range(3))

    bad = []
    for (P, Q), n in list(ec.items()):
        if P == "__degenerate__":
            bad.append((("degenerate",), 0, 0))
            continue
        if outer is not None and on_outer(P) and on_outer(Q):
            continue
        if n != 2 or ed[(P, Q)] != 0:
            bad.append(((P, Q), n, ed[(P, Q)]))
    plain = defaultdict(int)
    for a, b, c in tris:
        for p, q in ((a, b), (b, c), (c, a)):
            P, Q = verts[p], verts[q]
            if P == Q:
                continue
            if outer is not None and on_outer(P) and on_outer(Q):
                continue
            key = (P, Q) if P < Q else (Q, P)
            plain[key] += 1 if key[0] == P else -1
    plain_bad = [(kp, kq, n, plain.get((kq, kp), 0))
                 for (kp, kq), n in list(plain.items()) if plain.get((kq, kp), 0) != n]
    return bad, plain_bad


def run(label, radius, shell, max_lod, bbox=None):
    windows = build_windows(radius, max_lod, shell)
    weight = make_terrain()
    keys = collect_keys(windows, max_lod, bbox)
    verts, tris, stats = mesh_all(keys, weight)
    print(f"{label}: windows={windows} chunks={len(keys)}")
    for L in range(max_lod + 1):
        print(f"  LOD{L} tris={stats[L]}  (transition tris={stats[('trans', L)]})")
    outer = [(windows[max_lod][a][0] * CH * (1 << max_lod),
              windows[max_lod][a][1] * CH * (1 << max_lod)) for a in range(3)]
    nraw = len(tris)
    tris = dedupe(verts, tris)
    bad, plain_bad = check(verts, tris, outer)
    print(f"  vertices={len(verts)} triangles={len(tris)} (dropped {nraw - len(tris)} degenerate)")
    print(f"  manifold problems: {len(bad)}")
    for item in bad[:6]:
        print("   ", item)
    print(f"  winding problems: {len(plain_bad)}")
    for item in plain_bad[:6]:
        print("   ", item)
    ok = not bad and not plain_bad
    print("RESULT:", "WATERTIGHT" if ok else "CRACKS / OVERLAP")
    return ok, verts, tris, keys, windows


SUITE = [
    ((2, 2, 2), 1, 0), ((2, 2, 2), 1, 1), ((2, 2, 2), 1, 2),
    ((3, 3, 1), 1, 1), ((1, 3, 1), 1, 1), ((4, 2, 0), 1, 1),
    ((2, 2, 2), 2, 1), ((2, 2, 2), 2, 2), ((5, 5, 5), 2, 1),
    ((1, 1, 1), 2, 1), ((3, 3, 3), 3, 1), ((6, 2, 2), 3, 2),
    ((0, 0, 0), 2, 1), ((2, 5, 1), 2, 1),
]


def run_suite():
    """Every configuration must come out watertight; run after any change."""
    fails = 0
    for radius, shell, max_lod in SUITE:
        ok, *_ = run(f"radius={radius} shell={shell} maxlod={max_lod}", radius, shell, max_lod)
        fails += 0 if ok else 1
    print(f"SUITE: {len(SUITE) - fails}/{len(SUITE)} watertight")
    return fails == 0


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "dbg":
        ok, verts, tris, keys, windows = run("dbg", (2, 2, 2), 1, 1)
        import json
        json.dump({"verts": [[float(c) for c in p] for p in verts],
                   "tris": [[int(i) for i in t] for t in tris]},
                  open("lod3_dbg.json", "w"))
        sys.exit(0)
    run_suite()

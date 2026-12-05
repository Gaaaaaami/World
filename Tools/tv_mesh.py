"""Python mirror of the plugin mesher (TransvoxelMesher.cpp / TransvoxelTransition.cpp).

Coordinate convention (identical to the engine):
  * a chunk holds CHUNK^3 cells, addressed by chunk-local cell coordinates 0..CHUNK,
  * a voxel sample sits on a cell corner, i.e. an integer chunk-local cell coordinate,
  * a LOD-L chunk scales cells by step = 2^L LOD0 voxels,
  * vertices are written as interpolated chunk-local cell coordinates * step,
  * the caller adds the chunk origin:  globalLOD0 = (chunkIndex * CHUNK + localCell) * step.

Fractions keep vertices produced by two different chunks bit-identical whenever they are
supposed to coincide, which is what makes the watertightness test exact.
"""
from fractions import Fraction

from tv_tables import load

T = load()

CHUNK = 64
HALO = 1                     # engine halo depth in cells; transition samples are clamped to it

CORNER = [(0, 0, 0), (1, 0, 0), (0, 1, 0), (1, 1, 0),
          (0, 0, 1), (1, 0, 1), (0, 1, 1), (1, 1, 1)]

# Grid corner (row * 3 + col) -> bit in the 9-bit transition case index.
GRID_BIT = [0, 1, 2, 7, 8, 3, 6, 5, 4]
# Table corner 9..12 -> grid corner whose value it reuses.
COARSE_SRC = [0, 2, 6, 8]


def axis_and_sign(face):
    return face >> 1, (1 if (face & 1) else -1)


TANGENT = {0: (0, 2), 1: (2, 0), 2: (1, 0), 3: (0, 1), 4: (2, 1), 5: (1, 2)}


def tangent_axes(face):
    # (U, V, outward normal) is right handed on every face -> one winding rule everywhere.
    # Matches FTransvoxelMesher::TangentAxes in TransvoxelMesher.cpp.
    return TANGENT[face]


def interpolate(wa, wb):
    """t of the zero crossing on an edge, exactly like the C++ code (-WA / (WB - WA))."""
    wa = Fraction(wa)
    wb = Fraction(wb)
    den = wb - wa
    if den == 0:
        return Fraction(1, 2)
    return -wa / den


# ============================================================
# Regular cells (marching cubes), chunk-local cell range
# ============================================================
def generate_regular(data_at, lod, cell_min, cell_max, out, chunk=CHUNK):
    """data_at(cx, cy, cz) -> weight of the chunk-local cell corner (int cell coordinates)."""
    step = 1 << lod
    cache = {}
    vlist, tlist = out
    for x in range(cell_min[0], cell_max[0] + 1):
        for y in range(cell_min[1], cell_max[1] + 1):
            for z in range(cell_min[2], cell_max[2] + 1):
                w = [data_at(x + CORNER[c][0], y + CORNER[c][1], z + CORNER[c][2]) for c in range(8)]
                case = 0
                for c in range(8):
                    if w[c] < 0:
                        case |= (1 << c)
                if case == 0 or case == 255:
                    continue

                cls = T["regular_class"][case]
                counts, tris = T["regular_data"][cls]
                entries = T["regular_vertex"][case]

                verts = []
                for e in entries:
                    if e == 0:
                        break
                    a = (e >> 4) & 0xF
                    b = e & 0xF
                    if a >= 8 or b >= 8:
                        continue
                    oa, ob = CORNER[a], CORNER[b]
                    if oa[0] != ob[0]:
                        d = 0
                        start = (x + min(oa[0], ob[0]), y + oa[1], z + oa[2])
                    elif oa[1] != ob[1]:
                        d = 1
                        start = (x + oa[0], y + min(oa[1], ob[1]), z + oa[2])
                    else:
                        d = 2
                        start = (x + oa[0], y + oa[1], z + min(oa[2], ob[2]))

                    idx = cache.get((start, d))
                    if idx is None:
                        t = interpolate(w[a], w[b])
                        pa = (x + oa[0], y + oa[1], z + oa[2])
                        pb = (x + ob[0], y + ob[1], z + ob[2])
                        p = ((pa[0] + (pb[0] - pa[0]) * t) * step,
                             (pa[1] + (pb[1] - pa[1]) * t) * step,
                             (pa[2] + (pb[2] - pa[2]) * t) * step)
                        idx = len(vlist)
                        vlist.append(p)
                        cache[(start, d)] = idx
                    verts.append(idx)

                for k in range(counts & 0x0F):
                    i0, i1, i2 = tris[k * 3], tris[k * 3 + 1], tris[k * 3 + 2]
                    if i0 >= len(verts) or i1 >= len(verts) or i2 >= len(verts):
                        continue
                    # the engine emits (I0, I2, I1)
                    tlist.append((verts[i0], verts[i2], verts[i1]))


# ============================================================
# Transition cells of one face
# ============================================================
def generate_transition_face(data_at, lod, face, out, chunk=CHUNK):
    """Only this chunk's own high-resolution samples are read; reads that fall outside the
    padded grid are clamped exactly like WeightAt() in TransvoxelTransition.cpp."""
    step = 1 << lod
    axis, sign = axis_and_sign(face)
    uax, vax = tangent_axes(face)

    face_coord = chunk if sign > 0 else 0        # chunk face plane, in cell coordinates
    coarse_coord = face_coord + sign * 2         # one coarse voxel deeper = 2 fine cells

    def clamp_cell(v):
        if v < -HALO:
            return -HALO
        if v > chunk + HALO:
            return chunk + HALO
        return v

    vlist, tlist = out
    patches = chunk // 2
    cache = {}
    for pu in range(patches):
        u0 = pu * 2
        for pv in range(patches):
            v0 = pv * 2

            corn = []
            for k in range(9):
                r, c = k // 3, k % 3
                p = [0, 0, 0]
                p[axis] = face_coord
                p[uax] = u0 + r
                p[vax] = v0 + c
                corn.append(p)
            for m in range(4):
                p = list(corn[COARSE_SRC[m]])
                p[axis] = coarse_coord
                corn.append(p)

            w = [data_at(clamp_cell(corn[k][0]), clamp_cell(corn[k][1]), clamp_cell(corn[k][2]))
                 for k in range(9)]
            w += [w[COARSE_SRC[m]] for m in range(4)]   # coarse corner == fine sample under it

            case = 0
            for k in range(9):
                if w[k] < 0:
                    case |= (1 << GRID_BIT[k])
            if case == 0 or case == 511:
                continue

            class_and_flip = T["trans_class"][case]
            cls = class_and_flip & 0x7F
            flip = bool(class_and_flip & 0x80)
            counts, tris = T["trans_data"][cls]
            entries = T["trans_vertex"][case]

            verts = []
            for e in entries:
                if e == 0:
                    break
                a = (e >> 4) & 0xF
                b = e & 0xF
                if a > 12 or b > 12:
                    continue
                ca, cb = corn[a], corn[b]
                if ca[uax] != cb[uax]:
                    d = 0
                elif ca[vax] != cb[vax]:
                    d = 1
                else:
                    d = 2
                su = min(ca[uax], cb[uax])
                sv = min(ca[vax], cb[vax])
                layer = 1 if ca[axis] != face_coord else 0
                idx = cache.get((su, sv, d, layer))
                if idx is None:
                    t = interpolate(w[a], w[b])
                    p = tuple((Fraction(ca[i]) + (cb[i] - ca[i]) * t) * step for i in range(3))
                    idx = len(vlist)
                    vlist.append(p)
                    cache[(su, sv, d, layer)] = idx
                verts.append(idx)

            for k in range(counts & 0x0F):
                i0, i1, i2 = tris[k * 3], tris[k * 3 + 1], tris[k * 3 + 2]
                if i0 >= len(verts) or i1 >= len(verts) or i2 >= len(verts):
                    continue
                if flip:
                    tlist.append((verts[i0], verts[i1], verts[i2]))
                else:
                    tlist.append((verts[i0], verts[i2], verts[i1]))

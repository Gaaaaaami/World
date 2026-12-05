"""Compare streaming-window policies for watertightness / redundancy.

Policy A (current engine): every LOD window is loaded, shells overlap spatially.
Policy B (classic Transvoxel): a coarse chunk is dropped when the finer window fully covers
its span on all three axes, so each region of space has exactly one meshed chunk and a coarse
chunk only exists where it must bridge to unloaded fine terrain.

Both policies use the engine's transition rule: the COARSE side meshes its outer cell layer as
transition blocks, but only when both LOD-(L-1) chunks sharing that plane are loaded.
"""
import sys
from collections import defaultdict
from fractions import Fraction

import tv_mesh
from tv_mesh import generate_regular, generate_transition_face, axis_and_sign

CH = 8
tv_mesh.CHUNK = CH
MAXLOD = 2


def align_down(v, s):
    return (v // s) * s


def align_up(v, s):
    return -((-v) // s) * s


def build_windows(radius, extra, thickness):
    w = [[(align_down(-radius[a], 2), align_up(radius[a] + 1, 2)) for a in range(3)]]
    for L in range(1, extra + 1):
        prev = w[L - 1]
        row = []
        for a in range(3):
            lo = align_down(prev[a][0] - thickness, 2)
            hi = align_up(prev[a][1] + thickness, 2)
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


def fine_chunk_covering_face(key, face, step):
    """Mirror of VoxelLOD::FineChunkCoveringFace(Key, Face, Step)."""
    axis, sign = axis_and_sign(face)
    idx = key[axis]
    fine_idx = idx * 2 + (step + 1 if sign > 0 else 1 - step)
    out = list(key)
    out[axis] = fine_idx
    return (out[0], out[1], out[2], key[3] - 1)


def covered(windows, lod, chunk):
    """Is this LOD-(lod) chunk inside that LOD's loaded window?"""
    if lod < 0:
        return False
    for a in range(3):
        if not (windows[lod][a][0] <= chunk[a] < windows[lod][a][1]):
            return False
    return True


def same_lod_neighbour(key, face):
    axis, sign = axis_and_sign(face)
    out = list(key)
    out[axis] += 1 if sign > 0 else -1
    return tuple(out)


def skip_layer_mask(key, windows, enabled=True, require_same_lod_gap=True):
    """Mirror of UVoxelTerrainComponent::BuildChunkFineFaces().

    A LOD-L chunk's face plane is shared by exactly ONE LOD-(L-1) chunk (its [2i, 2i+2) span
    straddles the plane), so that single chunk - FineChunkCoveringFace(Key, Face, +1), which is
    VoxelLOD::FineNeighbour(Key, Face) - decides whether the face can be resampled. The other
    LOD-(L-1) chunk (Step = -1) is this chunk's own neighbour and only supplies its halo layer.

    require_same_lod_gap: Lengyel Figure 10 - a face that already has a loaded neighbour of the
    SAME LOD is meshed by that neighbour's regular cells, so it must NOT become transition
    blocks here or the plane gets meshed twice. The engine currently lacks this test.
    """
    if not enabled or key[3] == 0:
        return 0
    mask = 0
    for face in range(6):
        if require_same_lod_gap and covered(windows, key[3], same_lod_neighbour(key, face)):
            continue
        if covered(windows, key[3] - 1, fine_chunk_covering_face(key, face, +1)):
            mask |= 1 << face
    return mask


def sdf_box(x, y, z, xr, yr, zr):
    return max(xr[0] - x, x - xr[1], yr[0] - y, y - yr[1], zr[0] - z, z - zr[1])


def sdf_sphere(x, y, z, c, r):
    return (x - c[0]) ** 2 + (y - c[1]) ** 2 + (z - c[2]) ** 2 - r * r


def make_terrain():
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
    return lambda p: min(f(*p) for f in feats)


def chunk_box(key):
    step = 1 << key[3]
    o = tuple(key[a] * CH * step for a in range(3))
    return [(o[a], o[a] + CH * step) for a in range(3)]


def overlap(a, b):
    return all(a[i][0] < b[i][1] and b[i][0] < a[i][1] for i in range(3))


def collect_keys(windows, max_lod, bbox, drop_covered):
    keys = []
    for L in range(max_lod + 1):
        w = windows[L]
        rng = [range(w[a][0], w[a][1]) for a in range(3)]
        for x in rng[0]:
            for y in rng[1]:
                for z in rng[2]:
                    key = (x, y, z, L)
                    if drop_covered and covered_by_finer(key, windows):
                        continue
                    if bbox and not overlap(chunk_box(key), bbox):
                        continue
                    keys.append(key)
    return keys


def mesh_terrain(keys, windows, max_lod, weight, mask_kwargs=None):
    mask_kwargs = mask_kwargs or {}
    verts, tris = [], []
    stats = defaultdict(int)
    for key in keys:
        lod = key[3]
        step = 1 << lod
        origin = tuple(key[a] * CH * step for a in range(3))
        local_v, local_t = [], []

        def data_at(cx, cy, cz, origin=origin, step=step):
            return weight((origin[0] + cx * step, origin[1] + cy * step, origin[2] + cz * step))

        mask = skip_layer_mask(key, windows, True, **mask_kwargs)
        cmin = [0, 0, 0]
        cmax = [CH - 1] * 3
        for face in range(6):
            if mask & (1 << face):
                axis, sign = axis_and_sign(face)
                if sign < 0:
                    cmin[axis] += 1
                else:
                    cmax[axis] -= 1
        generate_regular(data_at, lod, cmin, cmax, (local_v, local_t), CH)

        for face in range(6):
            if mask & (1 << face):
                generate_transition_face(data_at, lod, face, (local_v, local_t), CH)
                stats["trans_faces"] += 1

        base = len(verts)
        for p in local_v:
            verts.append((p[0] + origin[0], p[1] + origin[1], p[2] + origin[2]))
        for t in local_t:
            tris.append((t[0] + base, t[1] + base, t[2] + base))
        stats["tris_lod%d" % lod] += len(local_t)
        stats["chunks_lod%d" % lod] += 1
    return verts, tris, stats


def axis_dir(p, q):
    same = [i for i in range(3) if p[i] == q[i]]
    if len(same) == 2:
        return [i for i in range(3) if i not in same][0]
    return None


def check(verts, tris):
    segs = defaultdict(list)
    plain = defaultdict(int)
    for tri in tris:
        a, b, c = tri
        for p, q in ((a, b), (b, c), (c, a)):
            P, Q = verts[p], verts[q]
            if P == Q:
                continue
            d = axis_dir(P, Q)
            if d is None:
                plain[(tuple(Fraction(v) for v in P), tuple(Fraction(v) for v in Q))] += 1
                continue
            other = [i for i in range(3) if i != d]
            key = (d, P[other[0]], P[other[1]])
            lo, hi = (P[d], Q[d]) if P[d] < Q[d] else (Q[d], P[d])
            segs[key].append((lo, hi, 1 if P[d] < Q[d] else -1))

    bad = []
    for key, items in segs.items():
        pts = sorted({p for lo, hi, _ in items for p in (lo, hi)})
        for i in range(len(pts) - 1):
            a, b = pts[i], pts[i + 1]
            net = sum(d for lo, hi, d in items if lo <= a and b <= hi)
            cover = sum(1 for lo, hi, _ in items if lo <= a and b <= hi)
            if net != 0 or cover != 2:
                bad.append((key, a, b, net, cover))

    plain_bad = [(kp, kq, n, plain[(kq, kp)]) for (kp, kq), n in list(plain.items())
                 if plain[(kq, kp)] != n]
    return bad, plain_bad


def run(label, radius, thickness, drop_covered, mask_kwargs=None):
    windows = build_windows(radius, MAXLOD, thickness)
    weight = make_terrain()
    bbox = [(-24, 112), (-24, 56), (-24, 56)]
    keys = collect_keys(windows, MAXLOD, bbox, drop_covered)
    verts, tris, stats = mesh_terrain(keys, windows, MAXLOD, weight, mask_kwargs)
    bad, plain_bad = check(verts, tris)

    print("=== %s ===" % label)
    for L in range(MAXLOD + 1):
        print("  LOD%d window %s chunks=%d tris=%d" %
              (L, windows[L], stats["chunks_lod%d" % L], stats["tris_lod%d" % L]))
    print("  transition faces: %d" % stats["trans_faces"])
    print("  vertices=%d triangles=%d" % (len(verts), len(tris)))
    print("  seam problems: axis=%d other=%d" % (len(bad), len(plain_bad)))
    for item in bad[:8]:
        d, u, v = item[0]
        print("    dir=%d at (%s,%s) [%s, %s] net=%s cover=%s" % (d, u, v, item[1], item[2], item[3], item[4]))
    for item in plain_bad[:6]:
        print("    ", item)
    print("  RESULT:", "WATERTIGHT" if not bad and not plain_bad else "CRACKS / OVERLAP")
    print()
    return not bad and not plain_bad


if __name__ == "__main__":
    results = []
    results.append(run("A: overlapping shells, all coarse kept, NO same-LOD test (current engine)",
                       (2, 2, 2), 1, False, {"require_same_lod_gap": False}))
    results.append(run("B: non-overlapping partition, covered coarse dropped, NO same-LOD test",
                       (2, 2, 2), 1, True, {"require_same_lod_gap": False}))
    results.append(run("C: overlapping shells + Figure 10 same-LOD gap test",
                       (2, 2, 2), 1, False, {"require_same_lod_gap": True}))
    results.append(run("D: non-overlapping partition + Figure 10 same-LOD gap test",
                       (2, 2, 2), 1, True, {"require_same_lod_gap": True}))
    sys.exit(0 if any(results) else 1)
